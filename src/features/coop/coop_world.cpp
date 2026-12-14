// SPDX-License-Identifier: GPL-3.0-or-later
//
// The shared world of a multiplayer game (docs/coop/architecture.md, sections 4 to 9): what each player's game tells
// the others while playing and what it does with what they tell it.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "audio/game/game_sound_driver.h"
#include "engine/chara/chara_library.h"
#include "engine/chara/runtime/chara_data.h"
#include "engine/chara/runtime/chara_models.h"
#include "engine/config/gameplay_config.h"
#include "engine/coop/comms_link.h"
#include "engine/coop/coop_link.h"
#include "engine/effects/map_lights.h"
#include "render/gpu/render_state.h"
#include "render/world/world_scene_source.h"
#include "engine/entities/anim_bank.h"
#include "engine/entities/character_record.h"
#include "engine/game_state/game_state.h"
#include "engine/game_state/save_record.h"
#include "engine/game_state/game_state_world.h"
#include "engine/game_state/session.h"
#include "engine/hooks/hook_bus.h"
#include "engine/gameflow/game/world_under_screen.h"
#include "engine/ids/game_numbers.h"
#include "engine/ids/ids.h"
#include "engine/inventory/game/inventory_host.h"
#include "engine/inventory/item_actions.h"
#include "engine/inventory/item_catalog.h"
#include "engine/game_state/game_state_inventory.h"
#include "engine/log/sh_log.h"
#include "engine/camera/precise_view.h"
#include "engine/camera/view_system.h"
#include "engine/devtools/free_camera_api.h"
#include "engine/maps/map_runtime.h"
#include "engine/math/precise_capture.h"
#include "engine/math/geometry_state.h"
#include "engine/player/harry_states.h"
#include "engine/player/player.h"
#include "engine/world/held_item.h"
#include "engine/world/runtime_pickups.h"
#include "engine/screens/paper_map_view.h"
#include "engine/scripting/saved_map_vars.h"
#include "features/coop/coop_comms.h"
#include "features/coop/coop_data.h"
#include "features/coop/coop_map_vars.h"
#include "features/coop/coop_marks.h"
#include "features/coop/coop_session.h"
#include "features/hud/overlay_text.h"
#include "media/fmv/movie_player.h"
#include "i18n/localization.h"
#include "input/camera_style.h"
#include "input/mouse_pointer.h"
#include "input/pad.h"
#include "input/touch/touch_controls.h"
#include "net/session/net_session.h"
#include "render/frame/frame.h"
#include "render/decals/pc_decals.h"
#include "render/overlay/overlay.h"
#include "render/scene/scene.h"

extern "C" void WorldGfx_PartnerDraw(void* bones, const char* glb, std::int32_t shift, std::int32_t held_item,
                                     std::int32_t light, std::int32_t hide_head);
extern "C" int Pc_Options_RequestLeave(void);
extern "C" void Combat_WeaponEffectSpawn(std::int32_t attack, std::int16_t rot_y, std::int16_t rot_x,
                                         sh::entities::BoneCoord* bones);
extern "C" void Sfx_WithFlagsAndPitchPlay(int sfx, const std::int32_t* position, std::int32_t volume,
                                          std::int32_t flags, std::int32_t pitch);
extern "C" void Sfx_WithPitchPlay(int sfx, const std::int32_t* position, std::int32_t volume, std::int8_t pitch);
// Combat (src/engine/chara/game/combat_host.cpp): another game's hit landed here, and the sound and blood of this
// player's hit on a partner.
// `from` is where the partner who struck stands (Q12 x, y, z), or null.
extern "C" void PcCombat_RemoteStrike(int slot, int attack, const std::int32_t* point, std::int32_t damage,
                                      const std::int32_t* push, const std::int32_t* from);
extern "C" void PcCombat_PartnerStruck(int attack, const std::int32_t* point);
// Harry's control and clips (src/engine/entities/game/player_scene_host.cpp): a revived player stands up and moves.
extern "C" void Player_ControlUnfreeze(bool set_idle);
extern "C" int g_PcAltCamApplied;    // the alternate camera made this frame's view (input/alt_camera_host.cpp)
extern "C" int g_playerHeadHidden;   // the last draw of Harry left his head out (render/world/chara_draw.cpp)
extern "C" void Player_AnimUnlock(void);

namespace sh::features::coop {

namespace net = sh::net;
namespace gs = sh::game_state;
namespace ent = sh::entities;
using sh::coop::ItemRole;

namespace {

constexpr int kNoticeEveryMs = 2000;
// How long a scene the host started waits for this game to be in play (a slow load) before it is dropped.
constexpr std::uint64_t kEventWaitMs = 60000;
// How soon after a scene returned to play its own trigger starting it again is that scene's second part (a few frames).
constexpr std::uint64_t kSceneSequelMs = 500;
// A player pulled into another's scene waits for that player's first state sent after the start: the start may come
// in the frame a room load moved him, before the state that shows where it put him.
constexpr std::uint64_t kPullWaitMs = 1000;
constexpr std::int64_t kPullRespawnDistance = 20 * 4096;  // Q12 metres
// A move of the player in one frame longer than this is a placing, not a walk or a run (Q12 metres).
constexpr std::int32_t kCameraSnapJump = 4 * 4096;

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

std::uint32_t tick() { return static_cast<std::uint32_t>(gs::tick_count()); }

// Tests (docs/coop/api.md): SH_COOP_TRACE_ENEMIES=1 logs every monster's place each frame of play, as its owner runs
// it and as each copy shows it, so how far a copy trails its owner can be measured from the logs.
bool trace_enemies() {
    static const bool on = [] {
        const char* v = std::getenv("SH_COOP_TRACE_ENEMIES");
        return v != nullptr && std::strcmp(v, "1") == 0;
    }();
    return on;
}

ent::CharacterSlots& slots() { return sh::game::session().system.characters; }

bool in_play() {
    const gs::GameState g = gs::game_state();
    return (g == gs::GameState::InGame || g == gs::GameState::MapEvent) && gs::map_events_loaded();
}

// A menu or a message over the game: the world goes on under it (Session::world_under_screen).
bool under_menu() {
    const gs::GameState g = gs::game_state();
    if (g == gs::GameState::InventoryScreen || g == gs::GameState::PaperMapScreen ||
        g == gs::GameState::OptionScreen || g == gs::GameState::LoadStatusScreen || g == gs::GameState::MapEvent) {
        return true;
    }
    const gs::SysState s = gs::sys_state();
    return g == gs::GameState::InGame && (s == gs::SysState::StatusMenu || s == gs::SysState::MapScreen ||
                                          s == gs::SysState::OptionsMenu || s == gs::SysState::ReadMessage);
}

// A scene, a load or anything else but play and the menus.
bool in_scene() {
    if (under_menu()) return false;
    return gs::game_state() != gs::GameState::InGame || gs::sys_state() != gs::SysState::Gameplay;
}

// A monster's blow or grab holds this player: a reaction (a grab, a pin, a throw, a hit, a fall, a get-up). The
// monster that holds him stays his, or the grab would end in another game that never began it.
bool player_held() {
    const std::int64_t state = sh::game::player().get(sh::game::PlayerVar::State);
    return gs::chara_health(0) > 0 && state >= sh::game::harry::state::kFirstReaction &&
           state <= sh::game::harry::state::kLastReaction;
}

std::uint32_t crc32(std::span<const std::uint32_t> words) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint32_t w : words) {
        for (int b = 0; b < 4; ++b) {
            crc ^= (w >> (8 * b)) & 0xFFu;
            for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

// The bits of a flag word that carry a named flag. Only those go between the games (the flag.set hook names them), so a
// bit without a name (flag 0, which events that mark nothing set) stays each game's own and is never compared.
std::uint32_t named_flag_bits(int word) {
    std::uint32_t mask = 0;
    for (int b = 0; b < 32; ++b) {
        if (sh::ids::flag_name(word * 32 + b) != nullptr) mask |= 1u << b;
    }
    return mask;
}

std::string chara_name(int chara_id) {
    const sh::chara::CharacterDef* def = sh::chara::type_def(chara_id);
    return def != nullptr ? def->folder : std::string();
}

bool is_enemy(int chara_id) {
    const sh::chara::CharacterDef* def = sh::chara::type_def(chara_id);
    return def != nullptr && def->enemy;
}

// The skeletons the partners are drawn with, kept from frame to frame: a partner's gun flash follows his hand. In
// static storage, not on the heap: the frame walk takes a tagged heap address (Android arm64) for a wild link and
// would pose the partner from the identity, out of sight.
std::array<std::array<ent::BoneCoord, ent::kPlayerBoneCount>, net::kMaxPlayers>& puppets() {
    static std::array<std::array<ent::BoneCoord, ent::kPlayerBoneCount>, net::kMaxPlayers> bones;
    return bones;
}

// While it lives, the weapon sounds played key their tones from a partner's weapon bank (`bank`: his Effects' own).
class WeaponSounds {
public:
    explicit WeaponSounds(const std::string& bank) {
        if (!bank.empty()) sh::audio::set_weapon_slot_override(sh::audio::partner_weapon_slot(bank));
    }
    ~WeaponSounds() { sh::audio::set_weapon_slot_override(-1); }
    WeaponSounds(const WeaponSounds&) = delete;
    WeaponSounds& operator=(const WeaponSounds&) = delete;
};

// The share of a ghost player's pixels left out (placed inside a partner, until the two step apart).
constexpr float kGhostSeeThrough = 0.5f;

// A ghost's smooth pulse `ms` after it began: 0 at the start, 1 after 700 ms, 0 again after 1400 ms.
float ghost_pulse(std::uint64_t ms) {
    constexpr double kCycleMs = 1400.0;
    const double phase = static_cast<double>(ms % 1400) / kCycleMs;
    return static_cast<float>(0.5 - 0.5 * std::cos(phase * 6.283185307179586));
}

std::int64_t dist2(std::int32_t ax, std::int32_t az, std::int32_t bx, std::int32_t bz) {
    const std::int64_t dx = static_cast<std::int64_t>(ax) - bx;
    const std::int64_t dz = static_cast<std::int64_t>(az) - bz;
    return dx * dx + dz * dz;
}

}  // namespace

// ---- attaching to the game ----------------------------------------------------------------------------------------

void Session::attach_world() {
    if (world_attached_) return;
    world_attached_ = true;
    sh::coop::Link& l = sh::coop::link();
    l.event_gate = &Session::gate_event;
    l.draw_partners = &Session::draw_partners;
    l.keep_world_running = [] { return true; };
    l.player_died = &Session::player_died;
    l.map_markers = &Session::map_markers;
    l.player_hidden = &Session::player_hidden;
    l.final_view = &Session::final_view_hook;
    l.watched_aim = &Session::watched_aim_hook;
    l.view_given = &Session::view_given_hook;
    l.inventory_view = &Session::inventory_view_hook;
    l.inventory_view_only = &Session::inventory_view_only_hook;
    l.player_see_through = &Session::player_see_through;
    l.give_max = &Session::give_max_hook;
    l.give = &Session::give_hook;
    l.give_open = &Session::give_open_hook;
    l.save_partners = &Session::save_partners_hook;
    l.load_partners = &Session::load_partners_hook;
    l.save_drops = &Session::save_drops_hook;
    l.load_drops = &Session::load_drops_hook;
    l.scene_skip = &Session::scene_skip_hook;
    l.player_sound = &Session::player_sound_hook;
    l.door_opened = &Session::door_opened_hook;
    l.player_flash = &Session::player_flash_hook;
    l.player_bullet_mark = &Session::player_bullet_mark_hook;
    l.player_strike = &Session::player_strike_hook;
    l.player_hit = &Session::player_hit_hook;
    l.player_struck = &Session::player_struck_hook;
    l.partner_blow = &Session::partner_blow_hook;
    l.monster_copy = &Session::monster_copy_hook;
    l.monster_health = &Session::monster_health_hook;
    l.monster_senses = &Session::monster_senses_hook;
    l.monster_target = &Session::monster_target_hook;
    l.pickup_ghost = &Session::pickup_ghost_hook;
    l.pickup_clearance = &Session::pickup_clearance_hook;
    l.scene_text_skipped = &Session::scene_text_skipped_hook;
    l.scene_text_advance = &Session::scene_text_advance_hook;
    l.scene_text_follow = &Session::scene_text_follow_hook;
    l.scene_page_turned = &Session::scene_page_turned_hook;
    sh::hooks::HandlerOptions o;
    o.owner = "silenthill";
    o.id = "coop";
    o.priority = -1000;  // after every mod: what was finally decided is shared
    hook_tokens_.push_back(sh::hooks::bus().on(
        "flag.set", [this](sh::hooks::Event& ev) { on_flag(ev.get_string("flag"), ev.get_bool("value")); }, o));
    hook_tokens_.push_back(sh::hooks::bus().on("item.pickup", [this](sh::hooks::Event& ev) { on_pickup(ev); }, o));
    // The shared world is the host's: only he saves it (his save keeps every partner by name), as at a save point;
    // nobody loads a save into it (the others' worlds would not follow): a session begins from a save instead.
    sh::hooks::HandlerOptions first = o;
    first.priority = 1000;
    hook_tokens_.push_back(sh::hooks::bus().on(
        "game.quick_save",
        [this](sh::hooks::Event& ev) {
            if (hosting_) {
                // The instant quick save writes the first quick slot without the save screen (whose game.save names
                // its slot).
                if (ev.get_bool("instant")) checkpoint_ = "q1";
                return;
            }
            notice("ui.coop.host_saves");
            ev.cancel("coop");
        },
        first));
    // The host's save is the session's last save point: a game everyone lost may continue from it.
    hook_tokens_.push_back(sh::hooks::bus().on(
        "game.save",
        [this](sh::hooks::Event& ev) {
            if (!hosting_) return;
            const std::int64_t slot = ev.get_int("slot");
            checkpoint_ = (ev.get_bool("quick") ? "q" : "") + std::to_string(slot);
            SH_LOG_INFO(GAME, "[COOP] the session's last save point is save %s", checkpoint_.c_str());
        },
        o));
    hook_tokens_.push_back(sh::hooks::bus().on(
        "game.quick_load",
        [this](sh::hooks::Event& ev) {
            notice("ui.coop.no_load");
            ev.cancel("coop");
        },
        first));
    last_pose_tick_ = last_enemy_tick_ = last_checksum_tick_ = 0;
    attach_comms();
}

void Session::detach_world() {
    stop_watching();
    detach_comms();
    for (const sh::hooks::Token t : hook_tokens_) sh::hooks::bus().off(t);
    hook_tokens_.clear();
    sh::coop::Link& l = sh::coop::link();
    l.event_gate = nullptr;
    l.draw_partners = nullptr;
    l.keep_world_running = nullptr;
    l.player_died = nullptr;
    l.map_markers = nullptr;
    l.player_hidden = nullptr;
    l.final_view = nullptr;
    l.watched_aim = nullptr;
    l.view_given = nullptr;
    l.inventory_view = nullptr;
    l.inventory_view_only = nullptr;
    l.player_see_through = nullptr;
    l.give_max = nullptr;
    l.give = nullptr;
    l.give_open = nullptr;
    if (!give_item_.empty()) give_window_close();
    give_item_.clear();
    l.save_partners = nullptr;
    l.load_partners = nullptr;
    l.save_drops = nullptr;
    l.load_drops = nullptr;
    l.scene_skip = nullptr;
    l.new_game_flags = nullptr;
    l.player_sound = nullptr;
    l.door_opened = nullptr;
    l.player_flash = nullptr;
    l.player_bullet_mark = nullptr;
    l.player_strike = nullptr;
    l.player_hit = nullptr;
    l.player_struck = nullptr;
    l.partner_blow = nullptr;
    l.monster_copy = nullptr;
    l.monster_senses = nullptr;
    l.monster_target = nullptr;
    l.pickup_ghost = nullptr;
    l.pickup_clearance = nullptr;
    l.scene_text_skipped = nullptr;
    l.scene_text_advance = nullptr;
    l.scene_text_follow = nullptr;
    l.scene_page_turned = nullptr;
    world_attached_ = false;
}

std::string Session::local_map() const {
    const char* name = gs::map_name(gs::current_map());
    return name != nullptr ? name : std::string();
}

// ---- each frame of play -------------------------------------------------------------------------------------------

void Session::world_frame(std::uint64_t now) {
    // The host is silent (host_wait_frame): this game plays on alone, its own player only, and the shared world (the
    // partners, the host's monsters, the events) stands until he is heard again.
    if (host_lost_ms_ != 0) return;
    const sh::coop::Rules& r = rules();
    const std::uint32_t t = tick();
    if (screen_refresh_) screen_refresh_ = !sh::inventory::game::refresh_open_screen();
    // Everyone is down: the game over runs here too, also when the play took the state back after check_all_down
    // asked for it (a session that ends meanwhile would leave a dead player in a black world).
    if (all_down_ && dead_ && !game_over_again_ && gs::game_state() == gs::GameState::InGame &&
        gs::sys_state() == gs::SysState::Gameplay) {
        game_over_again_ = true;
        SH_LOG_INFO(GAME, "[COOP] every player is down: the game over starts again here");
        gs::set_sys_state_next(gs::SysState::GameOver);
    }
    view_frame(now);
    if (!in_play()) {
        // A screen over the game (inventory, map, options): the others' worlds do not wait for it, so this one does
        // not either. Its monsters come on and may kill him; the screen closes for a player who is dying.
        const gs::GameState g = gs::game_state();
        const bool screen = g == gs::GameState::InventoryScreen || g == gs::GameState::PaperMapScreen ||
                            g == gs::GameState::OptionScreen || g == gs::GameState::LoadStatusScreen;
        if (!screen || !gs::map_events_loaded() || !last_state_) return;
        world_under_screen();
        effects_frame();
        if (t - last_pose_tick_ >= static_cast<std::uint32_t>(r.pose_every_ticks) || t < last_pose_tick_) {
            last_pose_tick_ = t;
            send_player_state();
        }
        if (t - last_enemy_tick_ >= static_cast<std::uint32_t>(r.enemies_every_ticks) || t < last_enemy_tick_ ||
            (t != last_enemy_tick_ && behaviour_news())) {
            last_enemy_tick_ = t;
            enemies_frame(now);
        }
        follow_frame(now);
        return;
    }
    // An examined picture is a screen of its own over the game; an item being taken and the "no map" message hold
    // the world's picture (the pause bit of the last frame, which the frame clears after this hook) and its update.
    const sh::game::Session& game = sh::game::session();
    const bool held = (game.system.process.music_status & sh::game::music_status::kPause) != 0 &&
                      !game.sys_flag(sh::game::sys_flag::kCutscene);
    if (gs::game_state() == gs::GameState::MapEvent || held) world_under_screen();
    if (!kit_given_ && gs::game_state() == gs::GameState::InGame && gs::sys_state() == gs::SysState::Gameplay) {
        give_kit();
    }
    // A script that gives the player back his own look (a story mod's sh.player.set_character(nil) as its main story
    // runs) gives him the character he plays in this session; a look of its own it sets stays.
    if (!worn_model_.empty() && sh::chara::CharaModels::model_override(sh::chara::kPlayerChara).empty()) {
        sh::chara::CharaModels::set_model_override(sh::chara::kPlayerChara, worn_model_);
    }
    scene_frame();
    pickup_frame();
    drops_frame();
    effects_frame();
    collide_with_partners();
    if (dead_) {
        spectate_frame(now);
    } else {
        camera_on_ = -1;
    }
    if (kit_given_) inventory_frame(now);
    // The pages of the paper map this player found go to everyone, as the flags do; so do the monsters killed for
    // good (each game decides that for its own kills, and one that was not there would bring the monster back).
    const std::uint32_t pages = sh::game::save_record().paper_maps;
    const bool new_dead = kit_given_ && note_enemies_dead();
    // So do the saved map variables (sh.map.set): a joiner's change goes to the host, whose value is the truth.
    std::vector<net::MapVarChange> vars;
    if (kit_given_ && (hosting_ || !start_sync_)) vars = map_vars_.news();
    if (!flag_out_.empty() || (kit_given_ && (pages & ~paper_maps_sent_) != 0) || new_dead || !vars.empty()) {
        last_flag_sent_ms_ = now;
        net::Flags f;
        f.changes = std::move(flag_out_);
        flag_out_.clear();
        f.paper_maps = pages;
        paper_maps_sent_ |= pages;
        if (new_dead) f.enemies_dead = enemies_dead_known_;
        f.map_vars = std::move(vars);
        if (hosting_) {
            net_->broadcast(f, t);
        } else {
            net_->send(0, f, t);
        }
    }
    if (t - last_pose_tick_ >= static_cast<std::uint32_t>(r.pose_every_ticks) || t < last_pose_tick_) {
        last_pose_tick_ = t;
        send_player_state();
    }
    // An owned monster whose behaviour changed is reported at once, not at the next report: its copies start the same
    // lunge when it does, however short the state.
    if (t - last_enemy_tick_ >= static_cast<std::uint32_t>(r.enemies_every_ticks) || t < last_enemy_tick_ ||
        (t != last_enemy_tick_ && behaviour_news())) {
        last_enemy_tick_ = t;
        enemies_frame(now);
    }
    follow_frame(now);
    if (hosting_ && (t - last_checksum_tick_ >= static_cast<std::uint32_t>(r.checksum_every_ticks) ||
                     t < last_checksum_tick_)) {
        last_checksum_tick_ = t;
        checksum_frame();
    }
    run_pending_events();
    if (trace_enemies()) {
        for (const auto& [slot, e] : enemies_) {
            const ent::Vec3 at = gs::chara_position(slot);
            int control = 0, step = 0, status = 0;
            std::int32_t anim_time = 0;
            gs::chara_control(slot, &control, &step);
            gs::chara_anim(slot, &status, &anim_time);
            SH_LOG_INFO(GAME, "[COOP] trace %s slot %d %s x %d z %d health %d state %d/%d clip %d report %d/%d clip %d",
                        e.chara.c_str(), slot, e.owner == local_index_ ? "own" : "copy", at.x, at.z,
                        gs::chara_health(slot), control, step, status >> 1, e.state.control, e.state.step,
                        e.state.anim_status >> 1);
        }
    }
}

// The world goes on under the screen as play runs it, without the player's input; nothing of it is drawn.
void Session::world_under_screen() {
    sh::frame::Frame& lists = sh::frame::frame();
    const std::uint64_t mark = lists.next_seq();
    std::vector<sh::scene::PrelitMesh>& meshes = sh::scene::current_frame().prelit;
    const std::size_t kept = meshes.size();
    const sh::math::GeometryState view = sh::math::geometry();
    sh::gameflow::game::update_world_under_screen();
    sh::math::geometry() = view;
    lists.discard_since(mark);
    if (meshes.size() > kept) meshes.erase(meshes.begin() + static_cast<std::ptrdiff_t>(kept), meshes.end());

    // A player who is out and watches opens the map and the inventory as he likes.
    if (gs::chara_health(0) > 0 || (dead_ && watching_ >= 0)) {
        closing_screen_ = false;
        return;
    }
    // Dying under a screen: it closes as Cancel would (as soon as it can), so he falls in the world.
    bool asked = false;
    switch (gs::game_state()) {
        case gs::GameState::InventoryScreen: asked = sh::inventory::game::leave_item_screen(); break;
        case gs::GameState::PaperMapScreen: asked = sh::screens::leave_paper_map_screen(); break;
        case gs::GameState::OptionScreen: asked = Pc_Options_RequestLeave() != 0; break;
        default: break;
    }
    if (asked && !closing_screen_) {
        closing_screen_ = true;
        SH_LOG_INFO(GAME, "[COOP] dying under a screen (game state %d): it closes",
                    static_cast<int>(gs::game_state()));
    }
}

void Session::give_kit() {
    kit_given_ = true;
    adopt_own_flags();
    clear_shot_lock();
    // The two games may start with different flags (another game's options, what its first map did on load): a
    // joiner takes the host's whole set once at the start, so the first sums compare like with like.
    if (!hosting_) {
        start_sync_ = true;
        net_->send(0, net::RepairRequest{1u << static_cast<int>(net::ChecksumPart::Flags)}, tick());
    }
    if (from_save_) {
        // The host's save holds his inventory; a joiner gets what he carried in it, else the starting kit.
        if (hosting_) return;
        if (restore_items_) {
            restore_items(*std::exchange(restore_items_, std::nullopt));
            return;
        }
    }
    if (late_) {
        // A game in progress: the host's weapons and tools as he sent them, then on him.
        bool loaded = false;
        for (const net::KitEntry& k : late_kit_) {
            const int id = sh::ids::item_number(k.item.c_str());
            if (id < 0) continue;
            if (gs::inventory_has(id)) {
                if (item_role(k.item) == ItemRole::Weapon) loaded = load_gun(id, k.count) || loaded;
                continue;
            }
            gs::inventory_add(id, k.count);
        }
        if (loaded) hand_from_slots();
        // Where the host stands now, facing as he does (he may have walked on while this map loaded); else where he
        // stood when he sent the start.
        std::int32_t x = late_x_, z = late_z_;
        std::int16_t yaw = late_yaw_;
        if (const auto host = partners_.find(0);
            host != partners_.end() && host->second.body.known() && host->second.body.newest().map == local_map()) {
            x = host->second.body.newest().x;
            z = host->second.body.newest().z;
            yaw = static_cast<std::int16_t>(host->second.body.newest().yaw);
        }
        gs::place_player(x, z, nullptr);
        gs::set_chara_rotation_y(0, yaw);
        // The room's spawn pass ran where the map put him, before he stood here: the monsters about the host (a
        // boss in its arena) are this game's too.
        gs::spawn_room_npcs_around_player();
        has_last_spot_ = false;
        watch_overlap(now_ms(), 0);
        SH_LOG_INFO(GAME, "[COOP] placed on the host at (%.3f, %.3f) facing %d", x / 4096.0, z / 4096.0,
                    static_cast<int>(yaw));
        SH_LOG_INFO(GAME, "[COOP] joined a game in progress: %d items from the host", static_cast<int>(late_kit_.size()));
        if (restore_items_) restore_items(*std::exchange(restore_items_, std::nullopt));
        return;
    }
    bool loaded = false;
    for (const sh::coop::KitItem& k : rules().starting_kit) {
        const int id = sh::ids::item_number(k.item.c_str());
        if (id < 0) {
            SH_LOG_WARN(GAME, "[COOP] starting kit: no item %s", k.item.c_str());
            continue;
        }
        const ItemRole role = item_role(k.item);
        const int count = k.count > 0 ? k.count : own_count(id);
        if (role == ItemRole::Weapon && gs::inventory_has(id)) {
            // The game's own start on a map (load_boot.json start_loadout) may have put the gun in his hands with
            // fewer rounds than the kit gives: it is loaded as the kit says.
            loaded = load_gun(id, count) || loaded;
            continue;
        }
        if (role != ItemRole::Consumable && gs::inventory_has(id)) continue;
        gs::inventory_add(id, count);
    }
    if (loaded) hand_from_slots();
    SH_LOG_INFO(GAME, "[COOP] starting kit given (%d items)", static_cast<int>(rules().starting_kit.size()));
    if (!start_story_flags_) return;
    // Every game put its player on the same map point with the same facing: the players stand inside each other, as
    // ghosts until they step apart (watch_overlap as the map arrives).
    const ent::Vec3 at = gs::chara_position(0);
    SH_LOG_INFO(GAME, "[COOP] the shared start: on %s at (%.3f, %.3f, %.3f) facing %d with every player",
                local_map().c_str(), at.x / 4096.0, at.y / 4096.0, at.z / 4096.0,
                static_cast<int>(gs::chara_rotation(0).y));
}

// The flags of a session's new game, set as its save is wiped and before its map loads.
void Session::new_game_flags_hook() {
    sh::coop::link().new_game_flags = nullptr;  // this start only
    Session& s = session();
    s.adopt_own_flags();
    if (!s.start_words_.empty()) {
        sh::game::SaveRecord& save = sh::game::save_record();
        const int words = std::min<int>(static_cast<int>(s.start_words_.size()), save.flag_words());
        for (int w = 0; w < words; ++w) save.set_flag_word(w, s.start_words_[static_cast<std::size_t>(w)]);
        const int end = sh::ids::flag_bit_end();
        for (const std::uint32_t bit : s.start_own_) {
            if (static_cast<int>(bit) < end) s.local_flags_.insert(static_cast<int>(bit));
        }
        SH_LOG_INFO(GAME, "[COOP] the host's flags set before the map loads (%d words, %d own)", words,
                    static_cast<int>(s.start_own_.size()));
        s.start_words_.clear();
        s.start_own_.clear();
        return;
    }
    if (!s.start_story_flags_) return;
    int set = 0;
    // Every game sets the same flags itself: none of them is news to the others.
    s.applying_remote_ = true;
    for (const std::string& name : rules().start_flags) {
        const int bit = sh::ids::flag_number(name.c_str());
        if (bit < 0) {
            SH_LOG_WARN(GAME, "[COOP] new_game: no flag %s", name.c_str());
            continue;
        }
        gs::set_event_flag(bit, true);
        ++set;
    }
    s.applying_remote_ = false;
    // The pages of the paper map the story before it gave (the town's, from the cafe): a shared start skips the
    // scene that hands it over.
    for (const std::string& page : rules().start_paper_maps) {
        const int number = sh::ids::paper_map_number(page.c_str());
        if (number < 0 || number >= 32) {
            SH_LOG_WARN(GAME, "[COOP] new_game: no paper map %s", page.c_str());
            continue;
        }
        gs::grant_paper_map(number);
    }
    SH_LOG_INFO(GAME, "[COOP] the shared start: %d flags of the story before it set, %d paper map pages held", set,
                static_cast<int>(rules().start_paper_maps.size()));
}

// The aim of a locked shot starts out as none. The game leaves it at zero until its first shot ends, and a first shot
// without a lock follows those zero angles straight into the floor: in a single-player game once a boot at nothing,
// in a shared game the first shot at a partner (whom aiming never locks on).
void Session::clear_shot_lock() {
    sh::game::Player& player = sh::game::player();
    player.set(sh::game::PlayerVar::TargetPitch, -1);
    player.set(sh::game::PlayerVar::TargetYaw, -1);
}

// ---- the inventories the host's save keeps -------------------------------------------------------------------------

std::vector<net::KitEntry> Session::own_items() const {
    std::vector<net::KitEntry> out;
    const sh::game::SaveRecord& save = sh::game::save_record();
    // The gun in hand keeps its rounds and the reserve in the hand while play runs (they go back to the slots when the
    // inventory opens): what he carries is the slots as they would be now.
    sh::inventory::Slots slots = sh::game_state::inventory_slots();
    const sh::game::PlayerCombat& combat = sh::game::session().system.combat;
    sh::inventory::HandAmmo hand;
    hand.clip = combat.ammo_loaded;
    hand.reserve = combat.ammo_total;
    if (combat.weapon_slot >= 0 && combat.weapon_slot < save.slot_count) {
        (void)sh::inventory::store_hand_ammo(slots, save.slot_count, combat.weapon_slot, hand,
                                             sh::inventory::game::item_rules());
    }
    for (int i = 0; i < save.slot_count && i < static_cast<int>(slots.size()); ++i) {
        const sh::inventory::Slot& it = slots[static_cast<std::size_t>(i)];
        const char* name = it.item > 0 && it.item != 0xFF ? sh::ids::item_name(it.item) : nullptr;
        if (name == nullptr || static_cast<int>(out.size()) >= net::kMaxKit) continue;
        out.push_back({name, static_cast<std::uint16_t>(std::clamp(it.count, 0, 0xFFFF))});
    }
    return out;
}

void Session::inventory_frame(std::uint64_t now) {
    if (viewing_ || now - last_inventory_ms_ < 1000) return;
    last_inventory_ms_ = now;
    std::vector<net::KitEntry> items = own_items();
    // The host keeps what each joiner carries (his save, his return after a drop): the items with the rounds in each
    // gun, and his health.
    const std::int32_t health = gs::chara_health(0);
    if (items == sent_items_ && health == sent_health_) return;
    sent_items_ = items;
    sent_health_ = health;
    net::Inventory m;
    m.player = static_cast<std::uint8_t>(local_index_);
    m.health = health;
    m.items = std::move(items);
    // Everyone knows what everyone carries: a player who is out may look at the one he watches.
    if (hosting_) {
        net_->broadcast(m, tick());
    } else {
        net_->send(0, m, tick());
    }
}

void Session::take_inventory(int peer, const net::Inventory& m) {
    if (!m.restore) {
        const int who = hosting_ ? peer : m.player;
        if (hosting_) {
            net::Inventory relayed = m;
            relayed.player = static_cast<std::uint8_t>(peer);
            net_->broadcast(relayed, tick(), peer);
        } else if (peer != 0) {
            return;
        }
        if (auto it = partners_.find(who); it != partners_.end() && who != local_index_) {
            it->second.items = m.items;
            it->second.health = m.health;
        }
    } else if (!hosting_ && peer == 0) {
        restore_view_inventory();
        // Below 0: he left while down and comes back down (his game plays the fall, and he waits for a revive).
        if (m.health > 0 || m.health == sh::coop::SavedPartner::kDown) restore_health_ = std::max(0, m.health);
        if (kit_given_) {
            restore_items(m.items);
        } else {
            restore_items_ = m.items;
        }
    }
}

// What a loaded save gives back replaces the inventory, never adds to it.
void Session::restore_items(const std::vector<net::KitEntry>& items) {
    // The slots themselves, as they are: what the hand holds is laid out again from the restored slots below.
    std::vector<std::pair<int, int>> held;
    for (const sh::game::SaveItem& it : sh::game::save_record().items) {
        if (it.item > 0 && it.item != 0xFF && it.count > 0) held.emplace_back(it.item, it.count);
    }
    // The game's take removes one at a time (a larger count takes nothing).
    for (const auto& [id, count] : held) {
        for (int k = 0; k < count; ++k) sh::inventory::game::take(id, 1);
    }
    for (const net::KitEntry& k : items) {
        const int id = sh::ids::item_number(k.item.c_str());
        if (id >= 0) gs::inventory_add(id, k.count);
    }
    // The gun in hand takes its rounds and reserve from the restored slots: the hand held those of the kit before.
    hand_from_slots();
    sent_items_.clear();
    if (restore_health_) gs::set_chara_health(0, *std::exchange(restore_health_, std::nullopt));
    SH_LOG_INFO(GAME, "[COOP] inventory restored as the host kept it (%d items, health %d)",
                static_cast<int>(items.size()), gs::chara_health(0));
}

void Session::send_restore(int peer) {
    const auto p = partners_.find(peer);
    if (p == partners_.end()) return;
    // A player who dropped out and came back (his game's id, else his name) gets what he had then; else what the
    // host's loaded save kept under his name.
    const auto back = dropped_of(p->second);
    const bool returned = back != dropped_.end();
    const auto from_save = restore_.find(p->second.name);
    if (!returned && from_save == restore_.end()) return;
    const sh::coop::SavedPartner kept = returned ? back->second : from_save->second;
    if (returned) {
        dropped_.erase(back);
        SH_LOG_INFO(GAME, "[COOP] player %d (%s) is back: his inventory (%d items) and health %d given back", peer,
                    p->second.name.c_str(), static_cast<int>(kept.items.size()), kept.health);
    }
    const sh::coop::SavedPartner* saved_partner = &kept;
    net::Inventory m;
    m.restore = true;
    m.health = saved_partner->health;
    for (const sh::coop::SavedPartner::Item& it : saved_partner->items) {
        if (static_cast<int>(m.items.size()) >= net::kMaxKit) break;
        m.items.push_back({it.item, static_cast<std::uint16_t>(std::clamp(it.count, 0, 0xFFFF))});
    }
    net_->send(peer, m, tick());
    p->second.items = m.items;
    p->second.health = m.health;
}

// What the host kept of a player who dropped out, by his game's id, else by his name: a game that lost its id (a phone
// stopped before its settings were written) still has his name.
Session::Dropped::iterator Session::dropped_of(const Partner& p) {
    auto back = dropped_.find(p.player_id.empty() ? "name:" + p.name : p.player_id);
    if (back == dropped_.end()) {
        back = std::find_if(dropped_.begin(), dropped_.end(), [&](const auto& d) { return d.second.name == p.name; });
    }
    return back;
}

std::vector<sh::coop::SavedPartner> Session::save_partners_hook() {
    std::vector<sh::coop::SavedPartner> out;
    const Session& s = session();
    if (!s.hosting_ || !s.playing()) return out;
    for (const auto& [i, p] : s.partners_) {
        sh::coop::SavedPartner sp;
        sp.name = p.name;
        sp.character = p.character;
        sp.health = p.health;
        for (const net::KitEntry& k : p.items) sp.items.push_back({k.item, k.count});
        out.push_back(std::move(sp));
    }
    return out;
}

void Session::load_partners_hook(const std::vector<sh::coop::SavedPartner>& partners) {
    Session& s = session();
    if (!s.hosting_ || !s.playing()) return;
    s.restore_.clear();
    for (const sh::coop::SavedPartner& p : partners) s.restore_[p.name] = p;
    for (const auto& [i, p] : s.partners_) s.send_restore(i);
    SH_LOG_INFO(GAME, "[COOP] the save holds %d partners", static_cast<int>(partners.size()));
}

// A gun's slot holds at least `rounds`; true when it had fewer.
bool Session::load_gun(int item, int rounds) {
    sh::game::SaveRecord& save = sh::game::save_record();
    for (int i = 0; i < save.slot_count && i < sh::game::SaveRecord::kItemSlots; ++i) {
        sh::game::SaveItem& it = save.items[i];
        if (it.item != item || it.count >= rounds) continue;
        it.count = static_cast<decltype(it.count)>(rounds);
        return true;
    }
    return false;
}

// The gun in hand takes its rounds and reserve from the slots again (they changed under it).
void Session::hand_from_slots() {
    sh::game::PlayerCombat& combat = sh::game::session().system.combat;
    const sh::game::SaveRecord& save = sh::game::save_record();
    if (save.equipped_weapon <= 0) return;
    const sh::inventory::Slots slots = sh::game_state::inventory_slots();
    for (int i = 0; i < save.slot_count && i < static_cast<int>(slots.size()); ++i) {
        if (slots[static_cast<std::size_t>(i)].item != save.equipped_weapon) continue;
        sh::inventory::HandAmmo hand;
        sh::inventory::ammo_on_equip(slots, save.slot_count, i, sh::inventory::game::item_rules(), hand);
        combat.weapon_slot = static_cast<std::int8_t>(i);
        combat.ammo_loaded = hand.clip;
        combat.ammo_total = hand.reserve;
        SH_LOG_INFO(GAME, "[COOP] the gun in hand has %d rounds and %d in reserve", hand.clip, hand.reserve);
        return;
    }
}

// What one of an item is when a kit names no count: a gun comes loaded with a full magazine (as the story hands it
// over), anything else is one.
int Session::own_count(int item) {
    const sh::items::ItemLibrary* lib = sh::inventory::item_catalog().library();
    const sh::items::WeaponDef* w = lib != nullptr ? lib->weapon_of_item(item) : nullptr;
    const int clip = w != nullptr ? lib->clip_capacity(w->number) : 0;
    return clip > 0 ? clip : 1;
}

std::vector<net::KitEntry> Session::late_kit() const {
    std::vector<net::KitEntry> kit;
    const sh::coop::Rules& r = rules();
    const sh::game::SaveRecord& save = sh::game::save_record();
    for (int i = 0; i < save.slot_count && i < sh::game::SaveRecord::kItemSlots; ++i) {
        const sh::game::SaveItem& it = save.items[i];
        const char* name = it.item > 0 && it.item != 0xFF ? sh::ids::item_name(it.item) : nullptr;
        if (name == nullptr || static_cast<int>(kit.size()) >= net::kMaxKit) continue;
        const ItemRole role = item_role(name);
        if (role == ItemRole::Weapon && r.late_weapons) {
            // A copy, never the host's own rounds: a gun with one full magazine, a melee weapon as it is.
            kit.push_back({name, static_cast<std::uint16_t>(own_count(it.item))});
        } else if (role == ItemRole::Tool && r.late_tools) {
            kit.push_back({name, static_cast<std::uint16_t>(std::max(1, it.count))});
        }
    }
    return kit;
}

void Session::late_start(int peer) {
    net::Start s;
    s.difficulty = static_cast<std::int8_t>(difficulty_);
    s.story = story_;
    s.allow_cheats = allow_cheats_;
    s.map = local_map();
    s.late = true;
    const ent::Vec3 p = gs::chara_position(0);
    s.yaw = static_cast<std::int16_t>(gs::chara_rotation(0).y);
    // He appears where the host stands, facing as he does: the two are ghosts to each other until they step apart.
    s.x = p.x;
    s.z = p.z;
    s.kit = late_kit();
    // The host's flags go with it: his game sets them before the map loads, so the map's one-time scenes count as
    // seen there and nothing plays again. A flag each player keeps for himself goes cleared, by its number.
    const sh::game::SaveRecord& save = sh::game::save_record();
    for (int w = 0; w < save.flag_words(); ++w) s.flag_words.push_back(save.flag_word(w));
    for (const int bit : local_flags_) {
        if (bit / 32 < static_cast<int>(s.flag_words.size())) {
            s.flag_words[static_cast<std::size_t>(bit / 32)] &= ~(1u << (bit % 32));
        }
        s.own_flags.push_back(static_cast<std::uint32_t>(bit));
    }
    net_->send(peer, s, tick());
    send_restore(peer);
    SH_LOG_INFO(GAME, "[COOP] player %d joins the game in progress on %s at (%.2f, %.2f) (%d kit items, %d flag words)",
                peer, s.map.c_str(), s.x / 4096.0, s.z / 4096.0, static_cast<int>(s.kit.size()),
                static_cast<int>(s.flag_words.size()));
}

// ---- bodies -------------------------------------------------------------------------------------------------------

void Session::send_player_state() {
    // While he watches a partner his own body stays where he fell: that is what the others see.
    if (dead_ && watching_ >= 0 && !fallen_.map.empty() && fallen_.map != local_map()) {
        // He went along to the others' map: he is there now (the map they see him on, where a save point there
        // brings him back), his body left behind on the map where he fell.
        fallen_ = own_state();
        fallen_.flags = net::player_flag::kDown;
    }
    const net::PlayerState s = dead_ && watching_ >= 0 ? fallen_ : own_state();
    if (dead_ && watching_ < 0) fallen_ = s;
    last_state_ = s;
    net_->send_own(s, tick());
}

net::PlayerState Session::own_state() const {
    net::PlayerState s;
    s.player = static_cast<std::uint8_t>(local_index_);
    s.map = local_map();
    const ent::Vec3 p = gs::chara_position(0);
    s.x = p.x;
    s.y = p.y;
    s.z = p.z;
    s.yaw = static_cast<std::int16_t>(gs::chara_rotation(0).y);
    s.health = gs::chara_health(0);
    std::uint16_t flags = net::player_flag::kVisible;
    if (dead_) flags |= net::player_flag::kDown;
    if (in_scene()) flags |= net::player_flag::kInScene;
    if (gs::game_state() != gs::GameState::InGame || under_menu()) flags |= net::player_flag::kInMenu;
    if (gs::player_aiming()) flags |= net::player_flag::kAiming;
    if (player_held()) flags |= net::player_flag::kHeld;
    {
        sh::game::Player& me = sh::game::player();
        const std::int64_t upper = me.get(sh::game::PlayerVar::UpperBody);
        namespace up = sh::game::harry::upper;
        // A runner blocked by his partner leaves the run animation at once, so the held run counts too.
        const bool run_held = me.get(sh::game::PlayerVar::RunInput) != 0 &&
                              me.get(sh::game::PlayerVar::MoveForward) != 0 && !gs::player_aiming();
        if (upper == up::kRunForward || upper == up::kRunRight || upper == up::kRunLeft || run_held) {
            flags |= net::player_flag::kRunning;
        }
    }
    if (sh::game::session().system.environment.flashlight_on != 0) flags |= net::player_flag::kFlashlight;
    s.flags = flags;
    const sh::world::HeldItemState& held = sh::world::held_item();
    if (held.item() != sh::world::HeldItemState::kNone && !held.hidden()) {
        if (const char* name = held.item() > 0 ? sh::ids::item_name(held.item()) : nullptr) s.held = name;
    }
    s.paper_map = static_cast<std::int16_t>(gs::save_paper_map());
    const ent::BoneCoord* bones = slots().player_bones;
    s.pose_count = static_cast<std::uint8_t>(std::min(ent::kPlayerBoneCount, net::kPoseBones));
    for (int b = 0; b < s.pose_count; ++b) {
        net::BonePose& bp = s.pose[static_cast<std::size_t>(b)];
        bp.rotation = sh::coop::quaternion_of(bones[b].local.m);
        if (b > 0) {
            for (int c = 0; c < 3; ++c) {
                bp.offset[static_cast<std::size_t>(c)] =
                    static_cast<std::int16_t>(std::clamp<std::int32_t>(bones[b].local.t[c], -32768, 32767));
            }
        }
    }
    return s;
}

void Session::take_player_state(int peer, const net::PlayerState& s, std::uint64_t now) {
    // A joiner speaks only for himself, to the host and over the mesh; the host relays each joiner's body to the
    // others he has no mesh link with. Only the host's relays name another player.
    const int who = hosting_ || peer != 0 ? peer : s.player;
    if (who == local_index_) return;
    if (hosting_) {
        net::PlayerState relayed = s;
        relayed.player = static_cast<std::uint8_t>(peer);
        net_->relay(peer, relayed, tick());
    }
    const auto it = partners_.find(who);
    if (it == partners_.end()) return;
    Partner& p = it->second;
    // His game is in the world now (a game in progress or a save he joined): what lies untaken is told to him, each
    // where it lies; a message before his map loaded would not reach the game.
    if (hosting_ && !p.drops_sent && !s.map.empty()) {
        p.drops_sent = true;
        send_drops(who);
    }
    sh::coop::BodyState b;
    b.at_ms = now;
    b.map = s.map;
    b.x = s.x;
    b.y = s.y;
    b.z = s.z;
    b.yaw = s.yaw;
    b.health = s.health;
    b.flags = s.flags;
    b.bone_count = std::min<int>(s.pose_count, sh::coop::kBodyBones);
    for (int k = 0; k < b.bone_count; ++k) {
        b.bones[static_cast<std::size_t>(k)].rotation = s.pose[static_cast<std::size_t>(k)].rotation;
        b.bones[static_cast<std::size_t>(k)].offset = s.pose[static_cast<std::size_t>(k)].offset;
    }
    p.body.push(b);
    // He arrived on a map, came back to life or came out of a scene (whose script may have put him, as it put every
    // player in it, on one point): he may stand inside this player.
    const bool left_scene = (p.flags & net::player_flag::kInScene) != 0 && (s.flags & net::player_flag::kInScene) == 0;
    if (p.map != s.map || !p.alive || left_scene) watch_overlap(now, who);
    p.map = s.map;
    p.health = s.health;
    p.flags = s.flags;
    p.alive = (s.flags & net::player_flag::kDown) == 0;
    p.held = s.held;
    p.paper_map = s.paper_map;
    p.last_state_ms = now;
}

std::string Session::glb_of(const std::string& character) const {
    const sh::coop::Playable* p = rules().playable(character);
    const int id = Pc_CharaIdFind(p != nullptr ? p->chara.c_str() : character.c_str());
    const sh::chara::CharacterDef* def = id > 0 ? sh::chara::type_def(id) : nullptr;
    // A character this game does not know (a mod it lacks) is drawn as Harry; so is one whose model it cannot read
    // (the renderer falls back to the player's own glb).
    if (def == nullptr) def = sh::chara::type_def(sh::chara::kPlayerChara);
    if (def == nullptr) return {};
    return !def->player_model.empty() ? def->player_model : def->model;
}

std::vector<sh::coop::MapMarker> Session::map_markers() {
    Session& s = session();
    std::vector<sh::coop::MapMarker> out;
    if (!s.playing()) return out;
    const auto hue_of = [](const std::string& character) {
        const sh::coop::Playable* p = rules().playable(character);
        return p != nullptr ? p->map_hue : 0.0f;
    };
    sh::coop::MapMarker me;
    me.local = true;
    me.hue = hue_of(s.character_);
    out.push_back(me);
    for (const auto& [i, p] : s.partners_) {
        if (!p.body.known() || p.map.empty()) continue;
        sh::coop::MapMarker m;
        m.map = p.map;
        m.x = p.body.newest().x;
        m.z = p.body.newest().z;
        m.heading = static_cast<std::int16_t>(p.body.newest().yaw);
        m.hue = hue_of(p.character);
        m.paper_map = p.paper_map;
        out.push_back(std::move(m));
    }
    return out;
}

void Session::draw_partners() {
    Session& s = session();
    std::vector<const void*> lights;
    if (s.playing()) s.draw_partner_bodies(lights);
    sh::effects::set_partner_flashlights(std::move(lights));
}

void Session::draw_partner_bodies(std::vector<const void*>& lights) {
    if (!in_play()) return;
    // A scene every player watches hides them; an event of this player alone (a pickup, a message) does not. A player
    // who is out sees the scene through the eyes of the partner he watches, whose character plays it there: that
    // one is drawn, as in his game.
    const bool scene_hides =
        rules().hide_partners_in_scenes && scene_ && gs::sys_state() == gs::SysState::EventCallback;
    const bool watching = dead_ && watching_ >= 0 && watching_ != kWatchingNobody;
    if (scene_hides && !watching) return;
    auto& puppet_bones = puppets();
    const std::string map = local_map();
    const std::uint64_t now = now_ms();
    const ent::BoneCoord* own = slots().player_bones;
    // One body on the player's skeleton, in the puppet frames of player `index`.
    const auto draw_body = [&](int index, const sh::coop::BodyState& b, const std::string& glb, const std::string& item,
                               float see_through, bool head_hidden) {
        if (glb.empty() || index < 0 || index >= static_cast<int>(puppet_bones.size())) return;
        std::array<ent::BoneCoord, ent::kPlayerBoneCount>& bones = puppet_bones[static_cast<std::size_t>(index)];
        for (int k = 0; k < ent::kPlayerBoneCount; ++k) {
            ent::BoneCoord& d = bones[static_cast<std::size_t>(k)];
            const ent::BoneCoord& src = own[k];
            d = src;
            d.child = nullptr;
            d.parent = src.parent != nullptr ? &bones[static_cast<std::size_t>(src.parent - own)] : nullptr;
            d.world_current = 0;
            if (k < b.bone_count) {
                sh::coop::matrix_of(b.bones[static_cast<std::size_t>(k)].rotation, d.local.m);
                if (k > 0) {
                    for (int c = 0; c < 3; ++c) d.local.t[c] = b.bones[static_cast<std::size_t>(k)].offset[c];
                }
            }
        }
        // The root's translation is in geometry units (Q8), as the game places its characters.
        bones[0].local.t[0] = b.x >> 4;
        bones[0].local.t[1] = b.y >> 4;
        bones[0].local.t[2] = b.z >> 4;
        sh::entities::anim_bank().posed_like(bones.data(), own);
        // His weapon in his hand and his flashlight, as his game shows them.
        const int held = item.empty() ? -1 : sh::ids::item_number(item.c_str());
        const bool light = (b.flags & net::player_flag::kFlashlight) != 0 && (b.flags & net::player_flag::kDown) == 0;
        if (light) lights.push_back(bones.data());
        sh::frame::state().see_through = see_through;
        WorldGfx_PartnerDraw(bones.data(), glb.c_str(), 1, held > 0 ? held : -1, light ? 1 : 0, head_hidden ? 1 : 0);
        sh::frame::state().see_through = 0.0f;
    };
    for (auto& [index, p] : partners_) {
        sh::coop::BodyState b;
        if (!p.body.known() || !p.body.sample(now, rules().interpolation_ms, b)) continue;
        if (b.map != map || (b.flags & net::player_flag::kVisible) == 0) continue;
        if (scene_hides && index != watching_) continue;
        // Watched through his eyes, his head is left out as his own game leaves it out.
        const bool head_hidden =
            dead_ && watching_ == index && (watched_mode_ & sh::coop::view_mode::kHeadHidden) != 0;
        draw_body(index, b, glb_of(p.character), p.held, p.overlapping ? kGhostSeeThrough : 0.0f, head_hidden);
        // His marker goes over the body as drawn now, through the camera that drew it: the overlay comes later in
        // the frame, when the newest state and the view may be others (a partner hit and pushed was drawn a tenth of a
        // second behind his newest state; another pass may have left the view elsewhere).
        const sh::world_scene::source::Camera cam = sh::world_scene::source::camera();
        constexpr int kHeadBone = 2;
        constexpr double kOverHead = 0.35 * 256.0;  // geometry units (+Y is down)
        const sh::camera::Matrix head =
            sh::camera::frame_world(&puppet_bones[static_cast<std::size_t>(index)][kHeadBone]);
        const double g[3] = {static_cast<double>(head.t[0]), head.t[1] - kOverHead, static_cast<double>(head.t[2])};
        Partner::Marker& m = p.marker;
        for (int r = 0; r < 3; ++r) m.view[r] = cam.m[r][0] * g[0] + cam.m[r][1] * g[1] + cam.m[r][2] * g[2] + cam.t[r];
        m.h = cam.h;
        m.ofs_x = cam.ofs_x;
        m.ofs_y = cam.ofs_y;
        m.x = b.x;
        m.z = b.z;
        m.at_ms = now;
    }
    // A player who is out: his own body (which follows the partner he watches, unseen) lies where he fell, as the
    // others see it.
    if (dead_ && watching_ >= 0 && fallen_.map == map && !scene_hides &&
        (fallen_.flags & net::player_flag::kVisible) != 0) {
        sh::coop::BodyState b;
        b.x = fallen_.x;
        b.y = fallen_.y;
        b.z = fallen_.z;
        b.flags = fallen_.flags;
        b.bone_count = std::min<int>(fallen_.pose_count, sh::coop::kBodyBones);
        for (int k = 0; k < b.bone_count; ++k) {
            b.bones[static_cast<std::size_t>(k)].rotation = fallen_.pose[static_cast<std::size_t>(k)].rotation;
            b.bones[static_cast<std::size_t>(k)].offset = fallen_.pose[static_cast<std::size_t>(k)].offset;
        }
        draw_body(local_index_, b, glb_of(character_), fallen_.held, 0.0f, false);
    }
}

// Players are solid to each other: nobody walks into a partner (as this game draws him), and two who stand inside
// each other (placed or pushed so) can step apart but come no closer. Each game moves only its own player, each
// frame, against where it left him the frame before.
void Session::collide_with_partners() {
    const std::string map = local_map();
    ent::Vec3 me = gs::chara_position(0);
    const bool had = has_last_spot_ && last_map_ == map;
    // A jump in one frame is a placing (the script of an event a partner started put him far from where he stood,
    // which the original's camera never had to follow so far): the camera is put there at once, not flown, and his
    // room is the one he stands in (a scene's frames take none, its light would stay the old room's).
    if (had && !dead_) {
        const double jx = static_cast<double>(me.x) - last_x_, jz = static_cast<double>(me.z) - last_z_;
        if (jx * jx + jz * jz > static_cast<double>(kCameraSnapJump) * kCameraSnapJump) {
            gs::snap_camera_to_player();
            gs::update_player_room();
            SH_LOG_INFO(GAME, "[COOP] placed %.1f m away: the camera is put there at once",
                        std::sqrt(jx * jx + jz * jz) / 4096.0);
        }
    }
    const std::int32_t radius = rules().player_radius;
    const bool scene = in_scene();
    if (!had || (was_in_scene_ && !scene)) watch_overlap(now_ms());
    was_in_scene_ = scene;
    overlap_frame(me, map);
    if (radius > 0 && !dead_ && gs::game_state() == gs::GameState::InGame &&
        gs::sys_state() == gs::SysState::Gameplay) {
        const double min = 2.0 * radius;
        const std::uint64_t now = now_ms();
        if (rules().push_enabled && !scene && !under_menu() && !player_held()) pushed_by_partners(me, map, now);
        bool moved = false;
        for (const auto& [index, p] : partners_) {
            if (!p.body.known() || p.map != map || !p.alive || p.overlapping) continue;
            sh::coop::BodyState b;
            if (!p.body.sample(now, rules().interpolation_ms, b) || b.map != map) continue;
            if (std::abs(b.y - me.y) > 2 * 4096) continue;  // another floor
            const double dx = static_cast<double>(me.x) - b.x;
            const double dz = static_cast<double>(me.z) - b.z;
            const double d = std::sqrt(dx * dx + dz * dz);
            if (d >= min) continue;
            // The nearest he may be: outside, the two radii; inside already, where he was.
            double allowed = min;
            double px = dx, pz = dz, pd = d;
            if (had) {
                px = static_cast<double>(last_x_) - b.x;
                pz = static_cast<double>(last_z_) - b.z;
                pd = std::sqrt(px * px + pz * pz);
                if (pd < min) allowed = pd;
            }
            if (d >= allowed) continue;
            double nx = 1.0, nz = 0.0;
            if (d > 1.0) {
                nx = dx / d;
                nz = dz / d;
            } else if (pd > 1.0) {
                nx = px / pd;
                nz = pz / pd;
            }
            me.x = b.x + static_cast<std::int32_t>(std::lround(nx * allowed));
            me.z = b.z + static_cast<std::int32_t>(std::lround(nz * allowed));
            moved = true;
        }
        if (moved) gs::set_chara_position(0, me);
    }
    has_last_spot_ = true;
    last_x_ = me.x;
    last_z_ = me.z;
    last_map_ = map;
}

// A partner running into this player pushes him out of his way: along the runner's direction and aside from it, as
// if he stepped there himself (the push goes into his own next move, through the wall pass). Not off a ledge or onto
// another height: a push stops where the ground under him would change. Each game pushes only its own player, and his
// place goes to the others as any move does.
void Session::pushed_by_partners(const ent::Vec3& me, const std::string& map, std::uint64_t now) {
    const sh::coop::Rules& r = rules();
    const double touch = 2.0 * r.player_radius + r.push_reach;
    double px = 0.0, pz = 0.0;
    for (const auto& [index, p] : partners_) {
        if (!p.body.known() || p.map != map || !p.alive || p.overlapping) continue;
        // Running (his game says so: held up by this player, his speed is none), not in a scene or a menu.
        if ((p.flags & net::player_flag::kRunning) == 0 ||
            (p.flags & (net::player_flag::kInScene | net::player_flag::kInMenu)) != 0) {
            continue;
        }
        sh::coop::BodyState b;
        if (!p.body.sample(now, r.interpolation_ms, b) || b.map != map) continue;
        if (std::abs(b.y - me.y) > 2 * 4096) continue;  // another floor
        const double dx = static_cast<double>(me.x) - b.x, dz = static_cast<double>(me.z) - b.z;
        const double d = std::sqrt(dx * dx + dz * dz);
        if (d >= touch || d < 1.0) continue;
        // His facing, as the game steps a player (x by the sine, z by the cosine of the heading).
        const double turn = 2.0 * 3.14159265358979 * static_cast<double>(b.yaw) / 4096.0;
        const double ux = std::sin(turn), uz = std::cos(turn);
        const double along = dx * ux + dz * uz;
        if (along <= 0.0) continue;  // behind him
        // Aside: the part of the way from the runner to him across the runner's direction.
        double sx = dx - along * ux, sz = dz - along * uz;
        const double side = std::sqrt(sx * sx + sz * sz);
        if (side > 1.0) {
            sx /= side;
            sz /= side;
        } else {
            sx = -uz;  // straight ahead of him: to one side all the same
            sz = ux;
        }
        // Mostly along his way, a little aside so he gets past.
        px += ux + 0.5 * sx;
        pz += uz + 0.5 * sz;
    }
    const double len = std::sqrt(px * px + pz * pz);
    if (len < 1e-6) return;
    const double step = static_cast<double>(r.push_speed) * gs::delta_time() / 4096.0;
    const auto dx = static_cast<std::int32_t>(std::lround(px / len * step));
    const auto dz = static_cast<std::int32_t>(std::lround(pz / len * step));
    if (dx == 0 && dz == 0) return;
    // The ground where the push would take his edge: a ledge, a step or nothing ends it.
    constexpr std::int32_t kNoGround = 8 * 4096;
    constexpr std::int32_t kSameGround = 1024;  // 0.25 m
    const double ahead = static_cast<double>(r.player_radius) / step + 1.0;
    const std::int32_t here = gs::ground_height(me.x, me.z);
    const std::int32_t there = gs::ground_height(me.x + static_cast<std::int32_t>(std::lround(dx * ahead)),
                                                 me.z + static_cast<std::int32_t>(std::lround(dz * ahead)));
    if (here == kNoGround || there == kNoGround || std::abs(there - here) > kSameGround) return;
    sh::game::add_outside_push(dx, dz);
}

// Two players placed inside each other (the start of a new game puts everyone at one point, a revive puts the
// revived where his reviver stands, a player arrives on a map at its door) would be pushed apart or stuck: until they
// step apart they pass through each other and both games draw both as ghosts. Only a placing starts it, never a walk
// into a partner, so players stay solid to each other in play.
void Session::watch_overlap(std::uint64_t now, int only) {
    constexpr std::uint64_t kWatchMs = 3000;  // a placing shows in the partner's reports within this
    for (auto& [i, p] : partners_) {
        if (only < 0 || i == only) p.overlap_check_ms = now + kWatchMs;
    }
}

void Session::overlap_frame(const ent::Vec3& me, const std::string& map) {
    const double min = 2.0 * rules().player_radius;
    const std::uint64_t now = now_ms();
    for (auto& [i, p] : partners_) {
        sh::coop::BodyState b;
        const bool here = p.body.known() && p.map == map && p.alive && !dead_ &&
                          p.body.sample(now, rules().interpolation_ms, b) && b.map == map;
        double d = 1e18;
        if (here && std::abs(b.y - me.y) <= 2 * 4096) {
            const double dx = static_cast<double>(me.x) - b.x, dz = static_cast<double>(me.z) - b.z;
            d = std::sqrt(dx * dx + dz * dz);
        }
        if (p.overlapping && d >= min) {
            p.overlapping = false;
            SH_LOG_INFO(GAME, "[COOP] this player and player %d (%s) stand apart: solid again", i, p.name.c_str());
        } else if (!p.overlapping && d < min && now < p.overlap_check_ms) {
            p.overlapping = true;
            p.overlap_check_ms = 0;
            SH_LOG_INFO(GAME,
                        "[COOP] this player and player %d (%s) were placed inside each other (%.2f m): ghosts "
                        "until they step apart",
                        i, p.name.c_str(), d / 4096.0);
        }
    }
}

float Session::player_see_through() {
    const Session& s = session();
    if (!s.playing()) return 0.0f;
    // A scene that hides the partners shows this player alone, whole, as the scene's player.
    if (rules().hide_partners_in_scenes && s.scene_ && gs::sys_state() == gs::SysState::EventCallback) return 0.0f;
    for (const auto& [i, p] : s.partners_) {
        if (p.overlapping) return kGhostSeeThrough;
    }
    return 0.0f;
}

// ---- flags --------------------------------------------------------------------------------------------------------

void Session::on_flag(const std::string& name, bool value) {
    if (applying_remote_) return;
    const int bit = sh::ids::flag_number(name.c_str());
    if (bit < 0) return;
    if (local_flags_.count(bit) != 0) return;
    if (const auto echo = remote_flags_.find(bit); echo != remote_flags_.end()) {
        const bool is_echo = echo->second.first == value && now_ms() - echo->second.second < 1000;
        remote_flags_.erase(echo);
        if (is_echo) return;
    }
    // A weapon or tool a script hands over where it lies (the steel pipe's question): each player takes his own.
    if (value) {
        for (const std::string& own : map_data(local_map()).own_flags) {
            if (sh::ids::flag_number(own.c_str()) != bit) continue;
            local_flags_.insert(bit);
            flag_out_.push_back({static_cast<std::uint32_t>(bit), true, true});
            return;
        }
    }
    flag_out_.push_back({static_cast<std::uint32_t>(bit), value});
}

void Session::adopt_own_flags() {
    const int end = sh::ids::flag_bit_end();
    for (const std::string& name : rules().own_flags) {
        const int bit = sh::ids::flag_number(name.c_str());
        if (bit >= 0 && bit < end) {
            local_flags_.insert(bit);
        } else {
            SH_LOG_WARN(GAME, "[COOP] own_flags: no flag %s", name.c_str());
        }
    }
}

bool Session::scene_runs_here() const {
    return !hosting_ && scene_ && scene_->running && scene_->map == local_map() &&
           gs::game_state() == gs::GameState::InGame && gs::sys_state() == gs::SysState::EventCallback;
}

// The host's flags that waited for this game's scene go in once it is over (or after a minute, whatever it does).
void Session::release_held_flags(bool scene_over) {
    constexpr std::uint64_t kHoldAtMostMs = 60000;
    if (held_flags_.empty() || (!scene_over && now_ms() - held_since_ms_ < kHoldAtMostMs)) return;
    std::vector<net::Flags> held = std::move(held_flags_);
    held_flags_.clear();
    releasing_held_ = true;
    for (const net::Flags& f : held) take_flags(0, f);
    releasing_held_ = false;
    SH_LOG_INFO(GAME, "[COOP] %zu flag message(s) of the host taken after the scene", held.size());
}

// The save's words of monsters killed for good, as bits set for the dead. True when one died that was not known yet
// (the words are taken as they are, so a save loaded since starts from its own).
bool Session::note_enemies_dead() {
    const sh::game::SaveRecord& save = sh::game::save_record();
    bool news = false;
    enemies_dead_known_.resize(sh::game::SaveRecord::kEnemyStateMaps, 0);
    for (int m = 0; m < sh::game::SaveRecord::kEnemyStateMaps; ++m) {
        const std::uint32_t dead = ~static_cast<std::uint32_t>(save.enemy_states[m]);
        news = news || (dead & ~enemies_dead_known_[static_cast<std::size_t>(m)]) != 0;
        enemies_dead_known_[static_cast<std::size_t>(m)] = dead;
    }
    return news;
}

// A partner's kills for good are this game's: a monster dead there does not come back here when this player enters
// its room. True when one was new here.
bool Session::take_enemies_dead(int peer, const std::vector<std::uint32_t>& dead) {
    if (dead.empty()) return false;
    sh::game::SaveRecord& save = sh::game::save_record();
    bool news = false;
    const std::size_t n = std::min<std::size_t>(dead.size(), sh::game::SaveRecord::kEnemyStateMaps);
    for (std::size_t m = 0; m < n; ++m) {
        const std::uint32_t alive = static_cast<std::uint32_t>(save.enemy_states[m]);
        if ((alive & dead[m]) == 0) continue;
        SH_LOG_INFO(GAME, "[COOP] map %zu: monsters 0x%x killed for good by player %d", m, alive & dead[m], peer);
        save.enemy_states[m] = static_cast<std::int32_t>(alive & ~dead[m]);
        news = true;
    }
    note_enemies_dead();
    return news;
}

// A partner's saved map variables: the host takes a joiner's change and sends it to everyone, the joiner too, so the
// games end on the host's value when two players set one at once.
void Session::take_map_vars(int peer, const std::vector<net::MapVarChange>& vars) {
    if (vars.empty()) return;
    std::vector<net::MapVarChange> taken = map_vars_.take(vars);
    if (taken.size() != vars.size()) {
        SH_LOG_WARN(GAME, "[COOP] %zu map variable value(s) from player %d name no variable here",
                    vars.size() - taken.size(), peer);
    }
    if (taken.empty()) return;
    SH_LOG_INFO(GAME, "[COOP] %zu map variable value(s) from player %d (%s[%u] = %d%s)", taken.size(), peer,
                sh::scripting::saved_map_vars()[taken.front().var].name.c_str(), taken.front().element,
                taken.front().value, taken.size() > 1 ? ", ..." : "");
    if (!hosting_) return;
    net::Flags out;
    out.paper_maps = sh::game::save_record().paper_maps;
    out.map_vars = std::move(taken);
    net_->broadcast(out, tick());
}

void Session::take_flags(int peer, const net::Flags& f) {
    if (!hosting_ && peer != 0) return;
    // A scene every player watches runs on this game's own flags until it ends here. Each game runs its script and
    // sets its flags itself; the host's game, a moment ahead, may already have set one that the script reads to choose
    // its way (a story mod's prologue that gives way to the next scene once its flag is set), and this game would
    // leave its scene before its own end (the map load at its end). The first flags of a game are not held.
    if (!start_sync_ && !releasing_held_ && (scene_runs_here() || !held_flags_.empty())) {
        if (held_flags_.empty()) held_since_ms_ = now_ms();
        held_flags_.push_back(f);
        release_held_flags(!scene_runs_here());
        return;
    }
    const int end = sh::ids::flag_bit_end();
    // The pages of the paper map any player found are every player's.
    sh::game::SaveRecord& record = sh::game::save_record();
    const std::uint32_t new_pages = f.paper_maps & ~record.paper_maps;
    if (new_pages != 0) {
        record.paper_maps |= new_pages;
        SH_LOG_INFO(GAME, "[COOP] paper map pages 0x%x from player %d", new_pages, peer);
    }
    paper_maps_sent_ |= f.paper_maps;
    const bool new_dead = take_enemies_dead(peer, f.enemies_dead);
    applying_remote_ = true;
    // A partner's weapon or tool pickup makes its flag each player's own. A script may have set it as a shared flag
    // first (the steel pipe's before its question): here it then stands only by the partner's pickup, since this
    // player's own pickup would have made it his already, so the item lies here again.
    const auto take_own = [&](std::uint32_t flag) {
        const int bit = static_cast<int>(flag);
        if (bit < end && local_flags_.insert(bit).second) gs::set_event_flag(bit, false);
    };
    if (f.full) {
        // The host's whole set (a repair): every shared flag as the host has it; each player's own stay, those the
        // host names among them too.
        for (const net::FlagChange& c : f.changes) {
            if (c.own) take_own(c.flag);
        }
        sh::game::SaveRecord& save = sh::game::save_record();
        // Words past the shorter set count too: a flag beyond the original's words that only one game set would
        // otherwise part the sums for good while no repair touched it.
        const int words = std::max<int>(static_cast<int>(f.words.size()), save.flag_words());
        std::string differed;
        int named = 0;
        std::string listed;  // coop_flags_diff: every flag that differed
        int listed_count = 0;
        for (int w = 0; w < words; ++w) {
            std::uint32_t keep_mask = ~named_flag_bits(w);
            for (int b = 0; b < 32; ++b) {
                if (local_flags_.count(w * 32 + b) != 0) keep_mask |= 1u << b;
            }
            const std::uint32_t now = save.flag_word(w);
            const std::uint32_t host = w < static_cast<int>(f.words.size()) ? f.words[static_cast<std::size_t>(w)] : 0u;
            const std::uint32_t next = (now & keep_mask) | (host & ~keep_mask);
            // The flags that differed, by name: what made the two games part (a few are enough for the log).
            for (int b = 0; b < 32 && named < 8; ++b) {
                if (((now ^ next) >> b & 1u) == 0) continue;
                const char* flag = sh::ids::flag_name(w * 32 + b);
                differed += std::string(differed.empty() ? "" : ", ") +
                            (flag != nullptr ? std::string(flag) : "#" + std::to_string(w * 32 + b)) +
                            ((next >> b & 1u) != 0 ? "=1" : "=0");
                ++named;
            }
            for (int b = 0; flags_diff_asked_ && b < 32; ++b) {
                if (((now ^ next) >> b & 1u) == 0) continue;
                const char* flag = sh::ids::flag_name(w * 32 + b);
                if (listed_count++ < 64) {
                    listed += std::string(listed.empty() ? "" : ", ") +
                              (flag != nullptr ? std::string(flag) : "#" + std::to_string(w * 32 + b)) +
                              ((next >> b & 1u) != 0 ? "=1" : "=0");
                }
            }
            if (next != now) {
                save.set_flag_word(w, next);
                for (int b = 0; b < 32; ++b) {
                    if (((now ^ next) >> b & 1u) != 0) remote_flags_[w * 32 + b] = {(next >> b & 1u) != 0, now_ms()};
                }
            }
        }
        SH_LOG_INFO(GAME, "[COOP] flags %s from the host (%d words)%s%s", start_sync_ ? "taken" : "repaired", words,
                    differed.empty() ? "" : ": ", differed.c_str());
        start_sync_ = false;
        if (flags_diff_asked_) {
            flags_diff_asked_ = false;
            flags_diff_ms_ = now_ms();
            flags_diff_ = listed_count == 0 ? std::string("none")
                                            : std::to_string(listed_count) + " differed, now as the host has them: " +
                                                  listed + (listed_count > 64 ? ", ..." : "");
            SH_LOG_INFO(GAME, "[COOP] coop_flags_diff: %s", flags_diff_.c_str());
        }
    }
    std::vector<net::FlagChange> forward;
    for (const net::FlagChange& c : f.changes) {
        if (c.own) {
            take_own(c.flag);
            forward.push_back(c);
            continue;
        }
        if (c.flag >= static_cast<std::uint32_t>(end)) continue;  // a name this game does not know: refused
        if (local_flags_.count(static_cast<int>(c.flag)) != 0) continue;
        if (gs::event_flag(static_cast<int>(c.flag)) != c.value) {
            gs::set_event_flag(static_cast<int>(c.flag), c.value);
            remote_flags_[static_cast<int>(c.flag)] = {c.value, now_ms()};
        }
        forward.push_back(c);
    }
    applying_remote_ = false;
    take_map_vars(peer, f.map_vars);
    if (f.full) map_vars_.news();  // the host's whole set: what this game holds now is what the host has
    if (hosting_ && (!forward.empty() || new_pages != 0 || new_dead)) {
        net::Flags out;
        out.changes = std::move(forward);
        out.paper_maps = record.paper_maps;
        if (new_dead) out.enemies_dead = enemies_dead_known_;
        net_->broadcast(out, tick(), peer);
    }
}

std::uint32_t Session::flags_crc() const {
    const sh::game::SaveRecord& save = sh::game::save_record();
    std::vector<std::uint32_t> words(static_cast<std::size_t>(save.flag_words()));
    for (int w = 0; w < save.flag_words(); ++w) {
        words[static_cast<std::size_t>(w)] = save.flag_word(w) & named_flag_bits(w);
    }
    for (const int bit : local_flags_) {
        if (bit / 32 < static_cast<int>(words.size())) words[static_cast<std::size_t>(bit / 32)] &= ~(1u << (bit % 32));
    }
    // A game that once set a flag past the original's words keeps that word when the flag is cleared again.
    while (!words.empty() && words.back() == 0) words.pop_back();
    // The saved map variables count too (none in the base game: its sums stay as they were).
    for (std::size_t i = 0; i < sh::scripting::saved_map_vars().size(); ++i) {
        for (const std::int64_t v : sh::scripting::saved_map_var_values(i))
            words.push_back(static_cast<std::uint32_t>(v));
    }
    return crc32(words);
}

void Session::checksum_frame() {
    net::Checksum c;
    c.parts.push_back({net::ChecksumPart::Flags, flags_crc()});
    net_->broadcast(c, tick());
}

void Session::take_checksum(int peer, const net::Checksum& c) {
    if (hosting_) {
        // A joiner's answer: his own sum, for coop_status.
        for (const net::ChecksumEntry& e : c.parts) {
            if (e.part == net::ChecksumPart::Flags) peer_flags_crc_[peer] = e.crc;
        }
        return;
    }
    if (peer != 0) return;
    for (const net::ChecksumEntry& e : c.parts) {
        if (e.part == net::ChecksumPart::Flags) host_flags_crc_ = e.crc;
    }
    if (kit_given_) {
        net::Checksum own;
        own.parts.push_back({net::ChecksumPart::Flags, flags_crc()});
        net_->send(0, own, tick());
    }
    // Changes still on their way either side make a difference that is no divergence: ask only when none are. A
    // flag this game sent may still be on its way to the host when the host's sum left it: a round trip and a half
    // second after it, a difference is not yet one.
    // Nothing is compared before this game has started and taken the host's flags (a joiner still loading).
    if (!kit_given_ || !flag_out_.empty() || map_vars_.pending() || start_sync_ || !held_flags_.empty() ||
        scene_runs_here())
        return;
    int ping = 0;
    for (const net::PeerInfo& info : net_->peers()) {
        if (info.index == 0) ping = info.ping_ms;
    }
    const std::uint64_t settle_ms = static_cast<std::uint64_t>(std::max(ping, 0)) + 500;
    if (now_ms() - last_flag_sent_ms_ < settle_ms) return;
    for (const net::ChecksumEntry& e : c.parts) {
        if (e.part != net::ChecksumPart::Flags) continue;
        ++checks_;
        if (e.crc == flags_crc()) {
            ++checks_matched_;
            continue;
        }
        if (tick() - repair_requested_tick_ < 60) return;
        ++repairs_;
        repair_requested_tick_ = tick();
        SH_LOG_INFO(GAME, "[COOP] flags differ from the host's: repair asked");
        net_->send(0, net::RepairRequest{1u << static_cast<int>(net::ChecksumPart::Flags)}, tick());
    }
}

void Session::send_full_flags(int peer) {
    const sh::game::SaveRecord& save = sh::game::save_record();
    net::Flags f;
    f.full = true;
    f.paper_maps = save.paper_maps;
    for (int m = 0; m < sh::game::SaveRecord::kEnemyStateMaps; ++m) {
        f.enemies_dead.push_back(~static_cast<std::uint32_t>(save.enemy_states[m]));
    }
    for (int w = 0; w < save.flag_words(); ++w) f.words.push_back(save.flag_word(w));
    for (const int bit : local_flags_) {
        if (bit / 32 < static_cast<int>(f.words.size()))
            f.words[static_cast<std::size_t>(bit / 32)] &= ~(1u << (bit % 32));
        f.changes.push_back({static_cast<std::uint32_t>(bit), true, true});
    }
    f.map_vars = MapVarSync::all();
    net_->send(peer, f, tick());
}

// ---- items --------------------------------------------------------------------------------------------------------

void Session::on_pickup(sh::hooks::Event& ev) {
    const std::string item = ev.get_string("item");
    const std::string flag = ev.get_string("flag");
    const ItemRole role = item_role(item);
    if (!flag.empty() && role != ItemRole::Weapon && role != ItemRole::Tool && playing()) {
        // An item taken once: while his question is open the others see it where it lies, as a ghost.
        const int bit = sh::ids::flag_number(flag.c_str());
        if (bit >= 0 && hosting_) {
            // The host's own pickup counts the moment it starts, unless a joiner's came first.
            if (const auto c = pickup_claims_.find(bit); c != pickup_claims_.end() && c->second.player != 0) {
                SH_LOG_INFO(GAME, "[COOP] %s is player %d's: this player's pickup is cancelled", item.c_str(),
                            c->second.player);
                ev.cancel("coop");
                return;
            }
            pickup_claims_[bit] = PickupClaim{0, now_ms()};
        }
        if (bit >= 0) {
            own_pickup_ = OwnPickup{bit, item, true, hosting_ ? 1 : 0, now_ms()};
            net::Pickup m{static_cast<std::uint8_t>(local_index_), item, static_cast<std::uint32_t>(bit),
                          net::PickupStage::Holds, local_map(),
                          static_cast<std::int32_t>(ev.get_int("x")), static_cast<std::int32_t>(ev.get_int("y")),
                          static_cast<std::int32_t>(ev.get_int("z"))};
            if (m.map.empty()) m.map = "-";
            if (hosting_) {
                net_->broadcast(m, tick());
            } else {
                net_->send(0, m, tick());
            }
        }
    }
    if (flag.empty() || (role != ItemRole::Weapon && role != ItemRole::Tool)) return;
    // A weapon or tool lies there for every player: its pickup flag is this player's alone.
    const int bit = sh::ids::flag_number(flag.c_str());
    if (bit < 0) return;
    local_flags_.insert(bit);
    flag_out_.push_back({static_cast<std::uint32_t>(bit), true, true});
}

std::vector<int> Session::partners_in_reach() const {
    std::vector<std::pair<std::int64_t, int>> near;
    if (!playing() || dead_) return {};
    const std::string map = local_map();
    const ent::Vec3 me = gs::chara_position(0);
    const std::int64_t reach = static_cast<std::int64_t>(rules().hand_over_radius) * rules().hand_over_radius;
    for (const auto& [i, p] : partners_) {
        if (!p.alive || p.map != map || !p.body.known()) continue;
        const std::int64_t d = dist2(me.x, me.z, p.body.newest().x, p.body.newest().z);
        if (d <= reach) near.emplace_back(d, i);
    }
    std::sort(near.begin(), near.end());
    std::vector<int> out;
    for (const auto& [d, i] : near) out.push_back(i);
    return out;
}

bool Session::can_give(const std::string& item) const {
    const ItemRole role = item_role(item);
    if (role == ItemRole::Weapon || role == ItemRole::Tool) return false;
    return !partners_in_reach().empty();
}

int Session::give_max_hook(int item, int count) {
    const Session& s = session();
    const char* name = item > 0 ? sh::ids::item_name(item) : nullptr;
    if (name == nullptr || count <= 0 || !s.can_give(name)) return 0;
    return item_role(name) == ItemRole::Consumable ? count : 1;
}

// The inventory's Give row: the Give window opens over the screen to choose the partner and the count.
void Session::give_hook(int item) {
    Session& s = session();
    const char* name = item > 0 ? sh::ids::item_name(item) : nullptr;
    if (name == nullptr || !s.can_give(name)) return;
    s.give_item_ = name;
    give_window_open();
}

bool Session::give_open_hook() { return give_window_shown(); }

Result<void> Session::open_give_window(const std::string& item) {
    if (!playing() || gs::game_state() != gs::GameState::InventoryScreen) {
        return Result<void>::fail("the inventory of a multiplayer game is not open");
    }
    const int id = sh::ids::item_number(item.c_str());
    sh::game::SaveRecord& save = sh::game::save_record();
    int slot = -1;
    for (int i = 0; id >= 0 && i < save.slot_count && slot < 0; ++i) {
        if (save.items[i].item == id) slot = i;
    }
    if (slot < 0) return Result<void>::fail("you do not have it");
    if (!can_give(item)) return Result<void>::fail("it cannot be given now (nobody near, or each player has his own)");
    // The ring turns to the item first, as the Give row of its commands would be reached.
    sh::game::session().system.inventory_selected = static_cast<std::uint8_t>(slot);
    sh::inventory::game::refresh_open_screen();
    give_hook(id);
    return Result<void>::ok();
}

sh::coop::GiveOffer Session::give_offer() const {
    sh::coop::GiveOffer o;
    if (give_item_.empty()) return o;
    const int id = sh::ids::item_number(give_item_.c_str());
    if (id < 0) return o;
    o.item = give_item_;
    o.label = "item." + std::string(sh::ids::display(give_item_)) + ".name";
    int count = 0;
    for (int i = 0; i < sh::game::save_record().slot_count; ++i) {
        const sh::game::SaveItem& it = sh::game::save_record().items[i];
        if (it.item == id) count += it.count;
    }
    o.max = item_role(give_item_) == ItemRole::Consumable ? count : std::min(count, 1);
    for (const int i : partners_in_reach()) {
        o.players.push_back({i, name_of(i), partners_.at(i).character});
    }
    return o;
}

Result<void> Session::give_to(int player, int count) {
    if (give_item_.empty()) return Result<void>::fail("no Give window is open");
    return hand_over(give_item_, player, count);
}

void Session::close_give() { give_item_.clear(); }

Result<void> Session::give(const std::string& item, int count) {
    const std::vector<int> near = partners_in_reach();
    if (!playing()) return Result<void>::fail("not in a multiplayer game");
    if (near.empty()) return Result<void>::fail(sh::i18n::ui_text("ui.coop.give.nobody"));
    return hand_over(item, near.front(), count);
}

Result<void> Session::hand_over(const std::string& item, int to, int count) {
    if (!playing()) return Result<void>::fail("not in a multiplayer game");
    const int id = sh::ids::item_number(item.c_str());
    if (id < 0) return Result<void>::fail("no item " + item);
    const ItemRole role = item_role(item);
    if (role == ItemRole::Weapon || role == ItemRole::Tool) return Result<void>::fail("each player has his own");
    if (!gs::inventory_has(id)) return Result<void>::fail("you do not have it");
    const std::vector<int> near = partners_in_reach();
    if (std::find(near.begin(), near.end(), to) == near.end()) {
        return Result<void>::fail(sh::i18n::ui_text("ui.coop.give.nobody"));
    }
    int taken = 0;
    for (int k = 0; k < std::max(1, count); ++k) {
        if (!sh::inventory::game::take(id, 1)) break;
        ++taken;
    }
    sh::inventory::game::tidy_live();
    if (taken == 0) return Result<void>::fail("you do not have it");
    screen_refresh_ = !sh::inventory::game::refresh_open_screen();
    net::Give g{static_cast<std::uint8_t>(local_index_), static_cast<std::uint8_t>(to), sh::ids::item_name(id),
                static_cast<std::uint16_t>(taken)};
    if (hosting_) {
        net_->send(to, g, tick());
    } else {
        net_->send(0, g, tick());
    }
    notice("ui.coop.give.done", name_of(to));
    SH_LOG_INFO(GAME, "[COOP] gave %d x %s to player %d", taken, item.c_str(), to);
    return Result<void>::ok();
}

void Session::take_give(int peer, const net::Give& g) {
    const int from = hosting_ ? peer : g.from;
    if (hosting_ && g.to != local_index_) {
        // To another joiner: the host passes it on.
        if (partners_.count(g.to) == 0) return;
        net::Give relayed = g;
        relayed.from = static_cast<std::uint8_t>(peer);
        net_->send(g.to, relayed, tick());
        return;
    }
    const int id = sh::ids::item_number(g.item.c_str());
    if (id < 0 || g.count == 0) return;
    restore_view_inventory();
    // A full inventory takes a new kind of item nowhere (the game's add would write past its slots): what does not
    // fit goes back to the giver, so nothing handed over is lost. A kind already held stacks.
    sh::game::SaveRecord& save = sh::game::save_record();
    int taken = g.count;
    if (save.slot_count >= sh::game::SaveRecord::kItemSlots) {
        taken = 0;
        for (int i = 0; i < save.slot_count && taken == 0; ++i) {
            sh::game::SaveItem& held = save.items[i];
            if (held.item != id || item_role(g.item) != ItemRole::Consumable) continue;
            taken = std::min<int>(g.count, std::max(0, 255 - held.count));
            held.count += taken;
        }
    } else {
        gs::inventory_add(id, g.count);
    }
    screen_refresh_ = !sh::inventory::game::refresh_open_screen();
    const auto it = partners_.find(from);
    const std::string from_name = it != partners_.end() ? it->second.name : std::string();
    if (taken > 0) notice(g.back ? "ui.coop.give.no_room" : "ui.coop.give.got", from_name);
    SH_LOG_INFO(GAME, "[COOP] got %d x %s %s player %d", taken, g.item.c_str(), g.back ? "back from" : "from", from);
    if (taken < g.count && !g.back) {
        net::Give back{static_cast<std::uint8_t>(local_index_), static_cast<std::uint8_t>(from), g.item,
                       static_cast<std::uint16_t>(g.count - taken), true};
        net_->send(hosting_ ? from : 0, back, tick());
        SH_LOG_INFO(GAME, "[COOP] no room for %d x %s: back to player %d", g.count - taken, g.item.c_str(), from);
    } else if (taken < g.count) {
        SH_LOG_WARN(GAME, "[COOP] %d x %s handed back found no room either", g.count - taken, g.item.c_str());
    }
}

// ---- map events: doors that need everyone, scenes everyone sees -----------------------------------------------------

bool Session::gate_event(int event, int sys_state, int param) {
    Session& s = session();
    return !s.playing() || s.gate(event, sys_state, param);
}

bool Session::gate(int event, int sys_state, int param) {
    // A player who is out (falling or watching) starts nothing: his body follows a partner. Only what the story's
    // flags start by themselves (an event without a trigger area) and that plays in each game alone runs in his game
    // too: the staff roll after the ending, which every game plays for itself.
    constexpr int kTriggerAlways = 0;
    if (dead_ && (sys_state != static_cast<int>(gs::SysState::EventCallback) || event < 0 ||
                  event >= gs::map_event_count() || gs::map_event(event).trigger_type != kTriggerAlways)) {
        return false;
    }
    // A joiner starts nothing before his game has the host's flags: a scene the others saw long ago would ask to
    // play again for everyone.
    if (!hosting_ && (!kit_given_ || start_sync_)) return false;
    const std::string map = local_map();
    // A scene's script that returned to play and is started again at once by its own trigger (its done flag still
    // clear) goes on with the state it left (the final boss's scenes end so: the first run plays the scene, the second
    // puts the scene's step back and sets the flag). As in a single game, each game runs its own second part where
    // its first one ended: nobody is asked, pulled in or started again.
    if (sys_state == static_cast<int>(gs::SysState::EventCallback)) {
        // Its end may not have been seen yet this frame (scene_frame() comes later).
        const bool ending_now = scene_ && scene_->map == map && scene_->event == event && scene_->running &&
                                gs::sys_state() == gs::SysState::Gameplay;
        const bool ended = ended_scene_ && ended_scene_->map == map && ended_scene_->event == event &&
                           now_ms() - ended_scene_->at_ms < kSceneSequelMs;
        if (ended_scene_ && (ended || ended_scene_->map != map)) ended_scene_.reset();
        if (ending_now || ended) {
            scene_ = SharedScene{map, event, false};
            if (hosting_) {
                // A joiner whose first part ends later (the done flag this part sets reaches him first, so his own
                // trigger stays still) runs it on this start.
                net::EventStart e{map, static_cast<std::uint16_t>(event), "", net::kSceneSequel};
                net_->broadcast(e, tick());
            } else {
                std::erase_if(pending_events_,
                              [&](const PendingEvent& p) { return p.sequel && p.map == map && p.event == event; });
                sequel_ran_ = EndedScene{map, event, now_ms()};
            }
            SH_LOG_INFO(GAME, "[COOP] %s event %d goes on here where its scene returned to play", map.c_str(), event);
            return true;
        }
    }
    // A start of it from another player waits to run here (run_pending_events): this game's own trigger, which
    // fires too once the flags it needs came over, is that start, not a second one for everyone.
    if (sys_state == static_cast<int>(gs::SysState::EventCallback) &&
        std::any_of(pending_events_.begin(), pending_events_.end(),
                    [&](const PendingEvent& p) { return !p.sequel && p.map == map && p.event == event; })) {
        return false;
    }
    const MapData& md = map_data(map);
    std::string name, handler, shape;
    if (sys_state == static_cast<int>(gs::SysState::EventCallback)) {
        if (const sh::maps::ModEventInfo* mod = sh::maps::map_runtime().mod_event_at_slot(param)) {
            name = mod->id;
            handler = mod->handler;
        } else if (const auto it = md.handlers.find(param); it != md.handlers.end()) {
            handler = it->second.name;
            shape = it->second.shape;
        }
    }
    if (sys_state == static_cast<int>(gs::SysState::SaveMenu0) ||
        sys_state == static_cast<int>(gs::SysState::SaveMenu1)) {
        // A save point: it brings a fallen partner back first; only the host keeps the story's save.
        for (const auto& [i, p] : partners_) {
            if (p.alive) continue;
            const ent::Vec3 me = gs::chara_position(0);
            net::Revive r{static_cast<std::uint8_t>(i), me.x, me.z, static_cast<std::int16_t>(gs::chara_rotation(0).y)};
            if (hosting_) {
                net_->send(i, r, tick());
            } else {
                net_->send(0, r, tick());
            }
            notice("ui.coop.revived", p.name);
            watch_overlap(now_ms(), i);
            return false;
        }
        if (!hosting_) {
            const std::uint64_t now = now_ms();
            if (now - wait_notice_ms_ > kNoticeEveryMs) {
                wait_notice_ms_ = now;
                notice("ui.coop.host_saves");
            }
            return false;
        }
        return true;
    }
    const bool loads_map = sys_state == static_cast<int>(gs::SysState::LoadOverlay);
    sh::coop::EventRule rule =
        sh::coop::event_rule(rules(), md.has_rules ? &md.rules : nullptr, name, handler, shape, loads_map);
    // A game script's own choice for its event (sh.coop.set_event_play), by the mod event's name or the handler.
    for (const std::string& key : {name, handler}) {
        if (key.empty()) continue;
        if (const auto it = script_event_play_.find(key); it != script_event_play_.end()) {
            rule.play = it->second;
            rule.radius = it->second == sh::coop::EventPlay::Door ? rules().map_door.radius : 0;
            break;
        }
    }
    // The game's Lua decides the story's own moments (scripts/game.lua): how the event plays, or to hold it while the
    // players it needs are not together (sh.coop.gather).
    if (sh::hooks::bus().has("coop.event")) {
        const char* plays[] = {"local", "gather", "door"};
        // The flag the event sets when it runs: the name of an event without a handler (a message, a room's door).
        const int done = event >= 0 && event < gs::map_event_count() ? gs::map_event(event).disabled_flag : 0;
        const char* done_name = done > 0 ? sh::ids::flag_name(done) : nullptr;
        sh::hooks::Event ev("coop.event", true);
        ev.set("map", map, true)
            .set("handler", handler, true)
            .set("flag", std::string(done_name != nullptr ? done_name : ""), true)
            .set("event", std::int64_t{event}, true)
            .set("kind", std::string(loads_map ? "door" : shape == "cutscene" ? "scene" : "event"), true)
            .set("play", std::string(plays[static_cast<int>(rule.play)]))
            .set("radius", std::int64_t{rule.radius});
        if (!sh::hooks::bus().emit(ev)) return false;
        if (const std::optional<sh::coop::EventPlay> play = sh::coop::event_play_from_name(ev.get_string("play"))) {
            rule.play = *play;
        }
        rule.radius = static_cast<std::int32_t>(std::clamp<std::int64_t>(ev.get_int("radius"), 0, INT32_MAX));
    }
    if (rule.play == sh::coop::EventPlay::Local) {
        if (sys_state == static_cast<int>(gs::SysState::LoadRoom)) passed_doors_.insert({map, event});
        return true;
    }
    if (dead_) return false;
    if (rule.radius > 0) {
        std::vector<sh::coop::PlayerSpot> spots;
        const ent::Vec3 me = gs::chara_position(0);
        spots.push_back({me.x, me.z, !dead_, true});
        for (const auto& [i, p] : partners_) {
            sh::coop::PlayerSpot spot;
            spot.alive = p.alive;
            spot.on_map = p.map == map && p.body.known();
            if (spot.on_map) {
                spot.x = p.body.newest().x;
                spot.z = p.body.newest().z;
            }
            spots.push_back(spot);
        }
        if (!sh::coop::everyone_near(spots, me.x, me.z, rule.radius)) {
            const std::uint64_t now = now_ms();
            if (now - wait_notice_ms_ > kNoticeEveryMs) {
                wait_notice_ms_ = now;
                notice(rules().wait_message.c_str());
            }
            return false;
        }
    }
    net::EventStart e{map, static_cast<std::uint16_t>(event), handler, static_cast<std::uint8_t>(local_index_)};
    if (hosting_) {
        net_->broadcast(e, tick());
        // His own trigger fired on the flag a partner's door set (the flags are shared): he goes through that door
        // first too, then the event runs here (run_pending_events).
        if (sys_state == static_cast<int>(gs::SysState::EventCallback) && door_needed(map, event) >= 0) {
            queue_started_event(map, event, local_index_);
            return false;
        }
        if (rule.play == sh::coop::EventPlay::Gather) scene_ = SharedScene{map, event, false};
        SH_LOG_INFO(GAME, "[COOP] %s event %d (%s) for everyone", map.c_str(), event,
                    handler.empty() ? (loads_map ? "map door" : "-") : handler.c_str());
        return true;
    }
    // A joiner asks; the host starts it for everyone, this game included.
    const std::uint64_t now = now_ms();
    if (now - wait_notice_ms_ > 500) {
        wait_notice_ms_ = now;
        net_->send(0, e, tick());
    }
    return false;
}

void Session::take_event_start(int peer, const net::EventStart& e) {
    if (hosting_) {
        // A joiner's request: started for everyone when it is on the host's map (a scene) or everyone gathered (a
        // door, checked by the joiner who stands there).
        if (e.map != local_map()) {
            // A map the host is not on: the players there play it, so the story goes on whoever reached it first.
            // The asking game's own trigger found that it can start; its repeats until it starts are that start.
            constexpr std::uint64_t kRepeatMs = 10000;
            const std::uint64_t now = now_ms();
            std::uint64_t& until = forwarded_events_[{e.map, e.event}];
            if (now < until) return;
            until = now + kRepeatMs;
            std::erase_if(forwarded_events_, [now](const auto& f) { return f.second < now; });
            net::EventStart out = e;
            out.by_player = static_cast<std::uint8_t>(peer);
            net_->broadcast(out, tick());
            SH_LOG_INFO(GAME, "[COOP] player %d starts %s event %d for the players there (the host is on %s)", peer,
                        e.map.c_str(), e.event, local_map().c_str());
            return;
        }
        // Only what could start here now: an event this game already played (its done flag set) or one whose
        // condition does not hold (a joiner whose flags are behind) is not played again for everyone.
        if (e.event >= gs::map_event_count()) return;
        // A request crossing the host's own start of the same event (both triggers fired at once) is that start.
        if (event_started(e.map, e.event)) {
            SH_LOG_INFO(GAME, "[COOP] player %d asked for %s event %d, which plays for everyone already", peer,
                        e.map.c_str(), e.event);
            return;
        }
        const gs::MapEvent ev = gs::map_event(e.event);
        if ((ev.disabled_flag != 0 && gs::event_flag(ev.disabled_flag)) ||
            (ev.required_flag != 0 && !gs::event_flag(ev.required_flag))) {
            SH_LOG_INFO(GAME, "[COOP] player %d asked for %s event %d, which cannot start here: refused", peer,
                        e.map.c_str(), e.event);
            return;
        }
        net::EventStart out = e;
        out.by_player = static_cast<std::uint8_t>(peer);
        net_->broadcast(out, tick());
        queue_started_event(e.map, e.event, peer);
        SH_LOG_INFO(GAME, "[COOP] player %d starts %s event %d for everyone", peer, e.map.c_str(), e.event);
        return;
    }
    if (peer != 0) return;
    if (e.by_player == net::kSceneSequel) {
        if (sequel_ran_ && sequel_ran_->map == e.map && sequel_ran_->event == e.event) {
            sequel_ran_.reset();
            return;
        }
        pending_events_.push_back({e.map, e.event, now_ms() + kEventWaitMs, -1, true});
        SH_LOG_INFO(GAME, "[COOP] %s event %d: the second part of its scene waits for this game's first", e.map.c_str(),
                    e.event);
        return;
    }
    if (event_started(e.map, e.event)) {
        SH_LOG_INFO(GAME, "[COOP] %s event %d plays here already: the host's second start of it is dropped",
                    e.map.c_str(), e.event);
        return;
    }
    queue_started_event(e.map, e.event, e.by_player);
}

int Session::door_needed(const std::string& map, int event) const {
    if (event < 0 || event >= gs::map_event_count()) return -1;
    const int needs = gs::map_event(event).required_flag;
    if (needs == 0) return -1;
    for (int d = 0; d < gs::map_event_count(); ++d) {
        const gs::MapEvent door = gs::map_event(d);
        if (d != event && door.sys_state == static_cast<int>(gs::SysState::LoadRoom) && door.disabled_flag == needs &&
            passed_doors_.count({map, d}) == 0) {
            return d;
        }
    }
    return -1;
}

void Session::queue_started_event(const std::string& map, int event, int by) {
    PendingEvent p{map, event, now_ms() + kEventWaitMs, by, false, now_ms()};
    if (const auto it = partners_.find(by); it != partners_.end() && it->second.body.known()) {
        p.starter_known = true;
        p.starter_x = it->second.body.newest().x;
        p.starter_z = it->second.body.newest().z;
    }
    pending_events_.push_back(p);
}

// The scene every player watches is this event, or it waits to start here.
bool Session::event_started(const std::string& map, int event) const {
    if (scene_ && scene_->map == map && scene_->event == event) return true;
    return std::any_of(pending_events_.begin(), pending_events_.end(),
                       [&](const PendingEvent& p) { return p.map == map && p.event == event; });
}

void Session::run_pending_events() {
    const std::uint64_t now = now_ms();
    while (!pending_events_.empty() && pending_events_.front().until_ms < now) pending_events_.pop_front();
    if (pending_events_.empty()) return;
    if (gs::game_state() != gs::GameState::InGame || gs::sys_state() != gs::SysState::Gameplay) return;
    const PendingEvent e = pending_events_.front();
    pending_events_.pop_front();
    if (e.map != local_map() || e.event < 0 || e.event >= gs::map_event_count()) return;
    const gs::MapEvent ev = gs::map_event(e.event);
    if (e.sequel) {
        // Where this game's own first part ended: the script goes on with the state it left there. A game that did not
        // play the first part has nothing to go on with.
        const bool here = scene_ && scene_->map == e.map && scene_->event == e.event;
        if (here && !scene_->running) {
            pending_events_.push_back(e);
            return;
        }
        if (!here && !(ended_scene_ && ended_scene_->map == e.map && ended_scene_->event == e.event)) {
            SH_LOG_INFO(GAME, "[COOP] %s event %d: its scene did not play here, so neither does its second part",
                        e.map.c_str(), e.event);
            return;
        }
        ended_scene_.reset();
        gs::map_event_start(e.event);
        scene_ = SharedScene{e.map, e.event, false};
        SH_LOG_INFO(GAME, "[COOP] runs the second part of %s event %d as the host's did", e.map.c_str(), e.event);
        return;
    }
    // A joiner's request the host's own trigger has played meanwhile is not played twice (a joiner's game follows
    // the host's start, whose done flag may arrive before it runs).
    if (hosting_ && ev.disabled_flag != 0 && gs::event_flag(ev.disabled_flag)) return;
    // An event whose start needs the flag a room's door sets (the darkness behind the Door of Eclipse) carries a
    // player who did not come through that door himself: he goes through it first, as its starter did, so the event
    // finds him where its starter was found (the room the door loads, with its light), then the event runs.
    if (const int d = e.door_run || dead_ ? -1 : door_needed(e.map, e.event); d >= 0) {
        passed_doors_.insert({e.map, d});
        gs::map_event_place_player(d);
        gs::map_event_start(d);
        PendingEvent after_door = e;
        after_door.door_run = true;
        after_door.until_ms = now + kEventWaitMs;
        pending_events_.push_front(after_door);
        SH_LOG_INFO(GAME, "[COOP] %s event %d needs door event %d first: this player goes through it", e.map.c_str(),
                    e.event, d);
        return;
    }
    if (ev.sys_state == static_cast<int>(gs::SysState::LoadOverlay)) gs::map_event_place_player(e.event);
    if (ev.sys_state == static_cast<int>(gs::SysState::LoadRoom)) passed_doors_.insert({e.map, e.event});
    // A scene another player's trigger started: this player is pulled in where that player stands, facing as he
    // does, so the scene (its walks, its camera about the player, its placings) plays for him as for the one who
    // started it; the two are ghosts to each other until they step apart.
    const auto starter = partners_.find(e.by);
    const bool pull = ev.sys_state == static_cast<int>(gs::SysState::EventCallback) && !dead_ &&
                      starter != partners_.end() && starter->second.alive && starter->second.body.known() &&
                      starter->second.body.newest().map == e.map;
    const sh::coop::BodyState* after = nullptr;
    bool warp = false;
    if (pull) {
        after = starter->second.body.first_after(e.got_ms);
        if (!after && now < e.got_ms + kPullWaitMs) {
            pending_events_.push_front(e);
            return;
        }
        const sh::coop::BodyState& b = after ? *after : starter->second.body.newest();
        const double wx = static_cast<double>(b.x) - e.starter_x, wz = static_cast<double>(b.z) - e.starter_z;
        warp = after && e.starter_known && wx * wx + wz * wz > static_cast<double>(kCameraSnapJump) * kCameraSnapJump;
    }
    if (warp) {
        // The event's script moved its starter (a door, a warp): it runs here as if this player had stepped in himself
        // and places him the same way, so he is not pulled to the starter first.
        SH_LOG_INFO(GAME, "[COOP] %s event %d places its players itself: player %d is not pulled first", e.map.c_str(),
                    e.event, local_index_);
        watch_overlap(now_ms(), e.by);
    } else if (pull) {
        const sh::coop::BodyState& b = after ? *after : starter->second.body.newest();
        const ent::Vec3 was = gs::chara_position(0);
        gs::place_player(b.x, b.z, nullptr);
        gs::set_chara_rotation_y(0, b.yaw);
        // A scene's frames take no room: without this he would watch it in the room he came from (its light).
        gs::update_player_room();
        // Pulled beyond a gate's reach (the starter's room load took him on: the stairwell to the roof), this player
        // missed that room's spawn pass, and with it the monster the scene is about.
        const std::int64_t dx = static_cast<std::int64_t>(b.x) - was.x, dz = static_cast<std::int64_t>(b.z) - was.z;
        if (dx * dx + dz * dz > kPullRespawnDistance * kPullRespawnDistance) gs::spawn_room_npcs_around_player();
        has_last_spot_ = false;
        watch_overlap(now_ms(), e.by);
        SH_LOG_INFO(GAME, "[COOP] pulled into %s event %d where player %d stands (%.3f, %.3f)", e.map.c_str(), e.event,
                    e.by, b.x / 4096.0, b.z / 4096.0);
    }
    gs::map_event_start(e.event);
    if (ev.sys_state == static_cast<int>(gs::SysState::EventCallback)) scene_ = SharedScene{e.map, e.event, false};
    SH_LOG_INFO(GAME, "[COOP] runs %s event %d as the host started it", e.map.c_str(), e.event);
}

// ---- scenes every player watches: one skip for all ----------------------------------------------------------------

void Session::scene_frame() {
    release_held_flags(!scene_runs_here());
    if (!scene_) return;
    if (scene_->map != local_map()) {
        scene_.reset();
        skip_in_.reset();
        skip_taken_step_ = -1;
        return;
    }
    const bool running = gs::game_state() == gs::GameState::InGame && gs::sys_state() == gs::SysState::EventCallback;
    if (running) {
        scene_->running = true;
        return;
    }
    if (scene_->running && gs::sys_state() == gs::SysState::Gameplay) {
        // The scene is over: a skip of it that did not land has nothing left to skip.
        ended_scene_ = EndedScene{scene_->map, scene_->event, now_ms()};
        scene_.reset();
        skip_in_.reset();
        skip_taken_step_ = -1;
        skip_sent_step_ = -1;
    }
}

bool Session::scene_shared() const { return playing() && scene_ && gs::sys_state() == gs::SysState::EventCallback; }

Result<void> Session::skip_scene() {
    if (!scene_shared()) return Result<void>::fail("no scene every player watches is playing");
    if (!hosting_ && skip_mode_ != net::SkipMode::Anyone) {
        return Result<void>::fail("only the host skips a scene for everyone");
    }
    skip_requested_ = true;
    return Result<void>::ok();
}

Result<void> Session::set_skip_mode(const std::string& mode) {
    if (!hosting_) return Result<void>::fail("only the host chooses who skips scenes");
    if (mode != "host" && mode != "anyone") {
        return Result<void>::fail("scenes are skipped by host or anyone, not " + mode);
    }
    skip_mode_ = mode == "anyone" ? net::SkipMode::Anyone : net::SkipMode::Host;
    broadcast_lobby();
    SH_LOG_INFO(GAME, "[COOP] scenes are skipped by %s, for everyone", mode.c_str());
    return Result<void>::ok();
}

Result<void> Session::set_friendly_fire(bool on) {
    if (!hosting_) return Result<void>::fail("only the host chooses friendly fire");
    friendly_fire_ = on;
    broadcast_lobby();
    SH_LOG_INFO(GAME, "[COOP] friendly fire %s", on ? "on" : "off");
    return Result<void>::ok();
}

Result<void> Session::set_friendly_fire_percent(int percent) {
    if (!hosting_) return Result<void>::fail("only the host chooses friendly fire");
    friendly_fire_percent_ = sh::coop::nearest_step(rules().friendly_fire_steps, percent);
    broadcast_lobby();
    SH_LOG_INFO(GAME, "[COOP] friendly fire hurts a partner with %d%% of an attack's power", friendly_fire_percent_);
    return Result<void>::ok();
}

Result<void> Session::set_monster_health(int percent) {
    if (!hosting_) return Result<void>::fail("only the host chooses the monsters' health");
    // Every monster of a running game was set up with the room's health; a new one would differ from the copies.
    if (phase_ != Phase::Hosting) return Result<void>::fail("ui.coop.monster_health.lobby_only");
    monster_health_percent_ = sh::coop::nearest_step(rules().monster_health_steps, percent);
    broadcast_lobby();
    SH_LOG_INFO(GAME, "[COOP] the monsters have %d%% of their health", monster_health_percent_);
    return Result<void>::ok();
}

Result<void> Session::set_revive_health(int percent) {
    if (!hosting_) return Result<void>::fail("only the host chooses the health after a revive");
    // Fixed with the room's other choices of the game once it starts.
    if (phase_ != Phase::Hosting) return Result<void>::fail("ui.coop.revive_health.lobby_only");
    revive_health_percent_ = sh::coop::nearest_step(rules().revive_health_steps, percent);
    broadcast_lobby();
    SH_LOG_INFO(GAME, "[COOP] a revived player gets up with %d%% of his health", revive_health_percent_);
    return Result<void>::ok();
}

Result<void> Session::set_event_play(const std::string& name, const std::string& play) {
    if (name.empty()) return Result<void>::fail("an event needs a name");
    if (play.empty()) {
        script_event_play_.erase(name);
        return Result<void>::ok();
    }
    const std::optional<sh::coop::EventPlay> p = sh::coop::event_play_from_name(play);
    if (!p) return Result<void>::fail("an event plays local, gather or door, not " + play);
    script_event_play_[name] = *p;
    return Result<void>::ok();
}

bool Session::scene_skip_hook(bool pressed) {
    Session& s = session();
    if (!s.scene_shared()) return pressed;
    const int step = static_cast<int>(sh::game::session().system.flow.sys_steps[0]);
    if (s.hosting_) {
        pressed = pressed || std::exchange(s.skip_requested_, false);
        if (pressed && s.skip_sent_step_ != step) {
            s.skip_sent_step_ = step;
            s.net_->broadcast(net::SceneSkip{s.scene_->map, static_cast<std::uint16_t>(s.scene_->event), step}, tick());
            SH_LOG_INFO(GAME, "[COOP] the host skips %s event %d at step %d for everyone", s.scene_->map.c_str(),
                        s.scene_->event, step);
        }
        return pressed;
    }
    // A joiner's scene follows the host's skip, once his own script has come as far. His own press asks the host to
    // skip it for everyone when the room lets anyone skip; else it does nothing.
    pressed = pressed || std::exchange(s.skip_requested_, false);
    if (pressed && s.leads_scene(s.scene_->map) && s.skip_asked_step_ != step) {
        s.skip_asked_step_ = step;
        s.net_->send(0, net::SceneSkip{s.scene_->map, static_cast<std::uint16_t>(s.scene_->event), step}, tick());
        SH_LOG_INFO(GAME, "[COOP] asks the host to skip %s event %d at step %d for everyone", s.scene_->map.c_str(),
                    s.scene_->event, step);
    }
    if (s.skip_in_ && s.skip_in_->map == s.scene_->map && s.skip_in_->event == s.scene_->event) {
        // The host's skip is this game's at once, wherever its script is (one behind would else play the scene on
        // to the host's step). A script that took it jumps; one that is where it cannot skip yet goes on a step and
        // asks again, so the skip stays until the script jumps or comes to the host's step.
        if (s.skip_taken_step_ >= 0 && step != s.skip_taken_step_ && step != s.skip_taken_step_ + 1) {
            SH_LOG_INFO(GAME, "[COOP] %s event %d skipped (step %d to %d) as the host skipped it at step %d",
                        s.scene_->map.c_str(), s.scene_->event, s.skip_taken_step_, step, s.skip_in_->step);
            s.skip_in_.reset();
            s.skip_taken_step_ = -1;
            return false;
        }
        if (step >= s.skip_in_->step && s.skip_taken_step_ >= 0) {
            SH_LOG_INFO(GAME, "[COOP] %s event %d at the host's skip step %d", s.scene_->map.c_str(), s.scene_->event,
                        step);
            s.skip_in_.reset();
            s.skip_taken_step_ = -1;
            return true;
        }
        s.skip_taken_step_ = step;
        return true;
    }
    return false;
}

int Session::scene_text_advance_hook(bool pressed) {
    Session& s = session();
    if (!s.scene_shared()) return -1;
    SharedScene& sc = *s.scene_;
    if (s.page_in_ && s.page_in_->map == sc.map && s.page_in_->event == sc.event) {
        sc.target = std::max<int>(sc.target, s.page_in_->page);
        s.page_in_.reset();
    }
    if (pressed && s.leads_scene(sc.map) && sc.target <= sc.pages && sc.pages < 0xFFFF) {
        sc.target = sc.pages + 1;
        const int step = static_cast<int>(sh::game::session().system.flow.sys_steps[0]);
        const net::SceneSkip m{sc.map, static_cast<std::uint16_t>(sc.event), step,
                               static_cast<std::uint16_t>(sc.target)};
        if (s.hosting_) {
            s.net_->broadcast(m, tick());
        } else {
            s.net_->send(0, m, tick());
        }
        SH_LOG_INFO(GAME, "[COOP] %s event %d: this player turns the text to page %d for everyone (step %d)",
                    sc.map.c_str(), sc.event, sc.target, step);
    }
    // A player who is out shows the text as the partner he watches shows it: his page turns when the partner's does,
    // timed pages included, not by this game's own timing.
    if (const int followed = s.followed_pages(); followed >= 0) return sc.pages < followed ? 1 : 0;
    return sc.pages < sc.target ? 1 : 0;
}

int Session::scene_text_follow_hook() {
    Session& s = session();
    if (!s.scene_shared()) return -1;
    const int followed = s.followed_pages();
    if ((followed >= 0) != s.scene_->followed) {
        s.scene_->followed = followed >= 0;
        SH_LOG_INFO(GAME, "[COOP] %s event %d: the text %s player %d's pages (here at %d)", s.scene_->map.c_str(),
                    s.scene_->event, followed >= 0 ? "follows" : "no longer follows", s.watching_, s.scene_->pages);
    }
    if (followed < 0) return -1;
    return s.scene_->pages < followed ? 1 : 0;
}

int Session::followed_pages() const {
    // The watched partner's views come at least once a second; longer without one, his text is not waited for.
    constexpr std::uint64_t kStaleMs = 3000;
    if (!dead_ || watching_ < 0 || watching_ == kWatchingNobody || !scene_) return -1;
    const WatchedPages& w = watched_pages_;
    if (w.player != watching_ || w.event != scene_->event || now_ms() - w.heard_ms > kStaleMs) return -1;
    const auto p = partners_.find(watching_);
    if (p == partners_.end() || p->second.map != scene_->map) return -1;
    return w.pages;
}

void Session::scene_page_turned_hook() {
    Session& s = session();
    if (!s.scene_shared()) return;
    ++s.scene_->pages;
    SH_LOG_INFO(GAME, "[COOP] %s event %d: text page %d turned here (the players are at %d)", s.scene_->map.c_str(),
                s.scene_->event, s.scene_->pages, s.scene_->target);
}

void Session::take_scene_page(int peer, const net::SceneSkip& m) {
    if (hosting_) {
        if (peer == 0) return;
        if (skip_mode_ != net::SkipMode::Anyone && m.map == local_map()) {
            SH_LOG_INFO(GAME, "[COOP] player %d asked to turn a scene's text: only the host does", peer);
            return;
        }
        net_->broadcast(m, tick(), peer);
    } else if (peer != 0) {
        return;
    }
    if (scene_ && scene_->map == m.map && scene_->event == m.event) {
        if (m.page > scene_->target) {
            scene_->target = m.page;
            SH_LOG_INFO(GAME, "[COOP] %s event %d: the text goes on to page %d (here at %d, step %d there)",
                        m.map.c_str(), m.event, m.page, scene_->pages, m.step);
        }
    } else {
        page_in_ = m;
    }
}

bool Session::leads_scene(const std::string& map) const {
    if (hosting_ || skip_mode_ == net::SkipMode::Anyone) return true;
    const auto host = partners_.find(0);
    return host == partners_.end() || host->second.map != map;
}

bool Session::scene_text_skipped_hook() {
    const Session& s = session();
    if (!s.playing() || !s.scene_) return false;
    if (s.hosting_) return s.skip_requested_;
    return s.skip_in_ && s.skip_in_->map == s.scene_->map && s.skip_in_->event == s.scene_->event;
}

void Session::take_scene_skip(int peer, const net::SceneSkip& m) {
    if (m.page > 0) {
        take_scene_page(peer, m);
        return;
    }
    if (hosting_) {
        // A joiner's skip: for everyone when the room lets anyone skip. The host's own scene is skipped here (its skip
        // goes to everyone); a scene the host does not watch is skipped by the others as the joiner asked.
        if (peer == 0 || (skip_mode_ != net::SkipMode::Anyone && m.map == local_map())) {
            SH_LOG_INFO(GAME, "[COOP] player %d asked to skip a scene: only the host skips", peer);
            return;
        }
        SH_LOG_INFO(GAME, "[COOP] player %d skips %s event %d for everyone", peer, m.map.c_str(), m.event);
        if (scene_shared() && scene_->map == m.map && scene_->event == m.event) {
            skip_requested_ = true;
        } else {
            net_->broadcast(m, tick());
        }
        return;
    }
    if (peer != 0) return;
    skip_in_ = m;
    skip_taken_step_ = -1;
    SH_LOG_INFO(GAME, "[COOP] the host skipped %s event %d at step %d", m.map.c_str(), m.event, m.step);
}

// ---- monsters -----------------------------------------------------------------------------------------------------

// Each monster is simulated by one player's game, its owner, as the host decides (pick_owner: the nearest player, the
// last attacker counted nearer, with hysteresis). The owner's game runs it as in a single-player game (it goes for
// him); every other game moves its copy towards the owner's reports. A hit is sent to every game, so each copy shows
// the blood and the flinch; the owner's copy is the one whose health counts.
void Session::enemies_frame(std::uint64_t now) {
    constexpr std::uint64_t kUnreportedMs = 3000;
    const std::string map = local_map();
    if (map != enemies_map_) {
        enemies_.clear();
        enemies_map_ = map;
    }
    const sh::coop::Rules& r = rules();
    const auto host = partners_.find(0);
    const bool host_here =
        hosting_ || (host != partners_.end() && host->second.map == map && host->second.body.known());
    net::EnemyStates out;
    out.map = map;
    for (int slot = 1; slot <= gs::kNpcSlots; ++slot) {
        const int chara = gs::chara_id(slot);
        if (chara <= 0 || !is_enemy(chara)) {
            enemies_.erase(slot);
            continue;
        }
        const std::string name = chara_name(chara);
        auto it = enemies_.find(slot);
        if (it == enemies_.end() || it->second.chara != name) {
            SharedEnemy e;
            e.chara = name;
            e.owner = 0;
            e.since_ms = now;
            e.state.health = gs::chara_health(slot);
            it = enemies_.insert_or_assign(slot, e).first;
        }
        SharedEnemy& e = it->second;
        const ent::Vec3 pos = gs::chara_position(slot);
        if (hosting_) {
            pick_owner(e, pos, now);
        } else if (!host_here) {
            // Nobody assigns the monsters of a map the host is not on: each game there runs its own, as alone.
            e.owner = local_index_;
        } else if (e.at_ms == 0 && e.owner != local_index_ && now - e.since_ms > kUnreportedMs) {
            // The host's game has no such monster (it spawned only here): it is this game's own, not a harmless copy.
            SH_LOG_INFO(GAME, "[COOP] %s (slot %d) has no report from the host: this game runs it", name.c_str(),
                        slot);
            e.owner = local_index_;
        }
        const std::int32_t health = gs::chara_health(slot);
        if (e.owner == local_index_) {
            net::EnemyState s;
            s.slot = static_cast<std::uint8_t>(slot);
            s.chara = name;
            s.x = pos.x;
            s.y = pos.y;
            s.z = pos.z;
            s.yaw = static_cast<std::int16_t>(gs::chara_rotation(slot).y);
            s.health = health;
            int control = 0, step = 0, status = 0;
            gs::chara_control(slot, &control, &step);
            gs::chara_anim(slot, &status, &s.anim_time);
            s.control = static_cast<std::uint8_t>(control);
            s.step = static_cast<std::uint8_t>(step);
            s.anim_status = static_cast<std::uint8_t>(status);
            s.target = static_cast<std::uint8_t>(e.owner);
            if (health > 0) e.lived = true;
            s.alert = e.sensed_ms != 0 && now - e.sensed_ms < static_cast<std::uint64_t>(r.monster_target.hunt_ms);
            e.state = s;
            e.at_ms = now;
            out.enemies.push_back(s);
            continue;
        }
        // A copy follows the owner's report (the hits on it went to every game as they landed: player_hit_hook).
        if (e.at_ms == 0) continue;
        const std::int64_t gap = dist2(pos.x, pos.z, e.state.x, e.state.z);
        ent::Vec3 next = pos;
        if (gap > static_cast<std::int64_t>(r.enemy_snap_distance) * r.enemy_snap_distance) {
            next = {e.state.x, e.state.y, e.state.z};
        } else {
            next.x += static_cast<std::int32_t>((static_cast<std::int64_t>(e.state.x - pos.x) * r.enemy_blend) >> 12);
            next.y += static_cast<std::int32_t>((static_cast<std::int64_t>(e.state.y - pos.y) * r.enemy_blend) >> 12);
            next.z += static_cast<std::int32_t>((static_cast<std::int64_t>(e.state.z - pos.z) * r.enemy_blend) >> 12);
        }
        gs::set_chara_position(slot, next);
        gs::set_chara_rotation_y(slot, e.state.yaw);
        const std::int32_t copy =
            sh::coop::copy_health(health, e.state.health, std::exchange(e.health_rose, false), e.lived);
        if (copy != health) gs::set_chara_health(slot, copy);
        // A copy killed here first takes the monster, so it dies in every game; a moment's wait lets the owner's report
        // of a monster that only hides its health (the Twinfeeler going under) catch up.
        constexpr std::uint64_t kDiedFirstMs = 500;
        if (!sh::coop::copy_died_first(copy, e.state.health, e.lived)) {
            e.died_here_ms = 0;
        } else if (e.died_here_ms == 0) {
            e.died_here_ms = now;
        } else if (now - e.died_here_ms >= kDiedFirstMs) {
            net::EnemyState s = e.state;
            s.health = copy;
            s.target = static_cast<std::uint8_t>(local_index_);
            if (hosting_) {
                SH_LOG_INFO(GAME, "[COOP] %s (slot %d) died here before player %d's: this game runs it now",
                            name.c_str(), slot, e.owner);
                e.owner = local_index_;
                e.owner_since_ms = now;
                e.died_here_ms = 0;
                e.state = s;  // dead with this game: pick_owner keeps it here
                continue;     // reported as this game's from the next frame
            }
            out.enemies.push_back(s);  // the host gives it to this game (take_enemies)
            continue;
        }
        if (hosting_) {
            // The host passes on what the owner reported, with the owner it decided (take_enemies passed each
            // report on as it came; this one also carries a change of owner, and stands in for a report lost).
            net::EnemyState s = e.state;
            s.target = static_cast<std::uint8_t>(e.owner);
            out.enemies.push_back(s);
        }
    }
    if (out.enemies.empty() || !host_here) return;
    // Long lists go in parts that fit the unreliable channel.
    while (!out.enemies.empty()) {
        net::EnemyStates part;
        part.map = out.map;
        const std::size_t n = std::min<std::size_t>(out.enemies.size(), 12);
        part.enemies.assign(out.enemies.begin(), out.enemies.begin() + static_cast<std::ptrdiff_t>(n));
        out.enemies.erase(out.enemies.begin(), out.enemies.begin() + static_cast<std::ptrdiff_t>(n));
        if (hosting_) {
            net_->broadcast(part, tick());
        } else {
            net_->send(0, part, tick());
        }
    }
}

// Another game runs the monster in `slot`: this game's copy only shows it and strikes nobody here (its blows land on
// the owner's player there), so a monster near several players hurts one of them at a time, as alone it hurts Harry.
bool Session::monster_copy_hook(int slot) {
    Session& s = session();
    if (!s.playing() || slot < 1 || slot > gs::kNpcSlots) return false;
    const auto it = s.enemies_.find(slot);
    if (it == s.enemies_.end() || it->second.owner == s.local_index_) return false;
    const int chara = gs::chara_id(slot);
    return chara > 0 && it->second.chara == chara_name(chara);
}

std::int32_t Session::monster_health_hook(int slot, std::int32_t health) {
    const Session& s = session();
    if (!s.playing() || s.monster_health_percent_ == 100 || slot < 1 || slot > gs::kNpcSlots) return health;
    const int chara = gs::chara_id(slot);
    if (chara <= 0 || !is_enemy(chara)) return health;
    const std::int32_t scaled = sh::coop::scaled_health(health, s.monster_health_percent_);
    SH_LOG_INFO(GAME, "[COOP] %s (slot %d) set up with %d health: %d at %d%%", chara_name(chara).c_str(), slot, health,
                scaled, s.monster_health_percent_);
    return scaled;
}

bool Session::stand_in_of(int slot, sh::coop::StandIn* out) const {
    if (!playing() || slot < 1 || slot > gs::kNpcSlots) return false;
    const auto it = enemies_.find(slot);
    if (it == enemies_.end() || it->second.owner == local_index_ || it->second.at_ms == 0) return false;
    const int chara = gs::chara_id(slot);
    if (chara <= 0 || it->second.chara != chara_name(chara)) return false;
    const auto p = partners_.find(it->second.owner);
    if (p == partners_.end() || !p->second.alive || !p->second.body.known()) return false;
    const std::string map = local_map();
    const std::uint64_t now = now_ms();
    const int delay = rules().interpolation_ms;
    sh::coop::BodyState b, before;
    if (!p->second.body.sample(now, delay, b) || b.map != map) return false;
    // His speed and heading over the last tenth of a second, as the game keeps them for Harry (a monster that leads
    // its leap aims where he is going).
    constexpr int kSpanMs = 100;
    if (!p->second.body.sample(now, delay + kSpanMs, before) || before.map != map) before = b;
    const double dx = static_cast<double>(b.x) - before.x, dz = static_cast<double>(b.z) - before.z;
    const double d = std::sqrt(dx * dx + dz * dz);
    out->x = b.x;
    out->y = b.y;
    out->z = b.z;
    out->yaw = b.yaw;
    out->move_speed = static_cast<std::int32_t>(std::lround(d * 1000.0 / kSpanMs));
    out->heading = d > 1.0 ? static_cast<std::int16_t>(
                                 static_cast<int>(std::lround(std::atan2(dx, dz) * 2048.0 / 3.14159265358979)) & 0xFFF)
                           : b.yaw;
    out->health = p->second.health > 0 ? p->second.health : b.health;
    out->held = (b.flags & net::player_flag::kHeld) != 0;
    return true;
}

bool Session::monster_target_hook(int slot, sh::coop::StandIn* out) { return session().stand_in_of(slot, out); }

bool Session::behaviour_news() const {
    if (enemies_map_ != local_map()) return false;
    for (const auto& [slot, e] : enemies_) {
        if (e.owner != local_index_ || e.at_ms == 0) continue;
        const int chara = gs::chara_id(slot);
        if (chara <= 0 || e.chara != chara_name(chara)) continue;
        int control = 0, step = 0, status = 0;
        std::int32_t time = 0;
        gs::chara_control(slot, &control, &step);
        gs::chara_anim(slot, &status, &time);
        if (control != e.state.control || (status >> 1) != (e.state.anim_status >> 1)) return true;
    }
    return false;
}

void Session::follow_frame(std::uint64_t now) {
    if (enemies_map_ != local_map()) return;
    for (auto& [slot, e] : enemies_) {
        if (e.at_ms == 0 || e.owner == local_index_) continue;
        const int chara = gs::chara_id(slot);
        if (chara <= 0 || e.chara != chara_name(chara)) continue;
        follow_owner(slot, e, now);
    }
}

void Session::follow_owner(int slot, SharedEnemy& e, std::uint64_t now) {
    const sh::coop::Rules& r = rules();
    const sh::chara::CharacterDef* def = sh::chara::type_def(gs::chara_id(slot));
    if (r.monster_target.copy_follow_ms <= 0 || def == nullptr || def->spawn_kind != "enemy") return;
    int control = 0, step = 0, status = 0;
    std::int32_t time = 0;
    gs::chara_control(slot, &control, &step);
    gs::chara_anim(slot, &status, &time);
    // A clip's start and its play are one clip (the packed status without bit 0).
    const bool same = control == e.state.control && (status >> 1) == (e.state.anim_status >> 1);
    if (same || e.state.health <= 0 || gs::chara_health(slot) <= 0) {
        e.apart_ms = 0;
        e.changed_ms = 0;
        return;
    }
    if (e.apart_ms == 0) e.apart_ms = now;
    // The owner's monster went on to a new state that this copy's AI has not reached (yet): taken after
    // copy_catch_s. A copy whose own AI went somewhere else: taken back after copy_follow_s.
    const bool missed =
        e.changed_ms != 0 && now - e.changed_ms >= static_cast<std::uint64_t>(r.monster_target.copy_catch_ms);
    const bool drifted = now - e.apart_ms >= static_cast<std::uint64_t>(r.monster_target.copy_follow_ms);
    if (!missed && !drifted) return;
    gs::set_chara_behaviour(slot, e.state.control, e.state.step, e.state.anim_status);
    e.apart_ms = 0;
    e.changed_ms = 0;
    SH_LOG_DEBUG(GAME, "[COOP] %s (slot %d) here took its owner's state %d/%d, clip %d (was %d/%d, clip %d)",
                 e.chara.c_str(), slot, e.state.control, e.state.step, e.state.anim_status >> 1, control, step,
                 status >> 1);
}

void Session::take_over(SharedEnemy& e, const net::EnemyState& last, std::uint64_t now) {
    if (!last.alert) return;
    e.hunt_until_ms = now + static_cast<std::uint64_t>(rules().monster_target.hunt_ms);
    SH_LOG_INFO(GAME, "[COOP] %s (slot %d) comes to this game hunting", e.chara.c_str(), last.slot);
}

// A monster's AI looks or listens for this game's player. The owner's game remembers when it found him (its reports
// say it hunts); one taken over from a hunt finds him while he is within hunt_m, as the old target was found.
bool Session::monster_senses_hook(int slot, bool sensed) {
    Session& s = session();
    if (!s.playing()) return sensed;
    const auto it = s.enemies_.find(slot);
    if (it == s.enemies_.end()) return sensed;
    if (it->second.owner != s.local_index_) {
        // A copy looks for the partner it goes for: it finds him when its owner's AI did.
        sh::coop::StandIn t;
        return sensed || (it->second.state.alert && s.stand_in_of(slot, &t));
    }
    SharedEnemy& e = it->second;
    const std::uint64_t now = now_ms();
    if (sensed) {
        e.sensed_ms = now;
        return true;
    }
    if (now >= e.hunt_until_ms || s.dead_) return false;
    const ent::Vec3 at = gs::chara_position(slot);
    const ent::Vec3 me = gs::chara_position(0);
    const std::int64_t r = rules().monster_target.hunt_radius;
    return dist2(at.x, at.z, me.x, me.z) <= r * r;
}

void Session::take_enemies(int peer, const net::EnemyStates& states, std::uint64_t now) {
    if (states.map != local_map()) return;
    net::EnemyStates forward;
    forward.map = states.map;
    for (const net::EnemyState& s : states.enemies) {
        auto it = enemies_.find(s.slot);
        if (it == enemies_.end() || it->second.chara != s.chara) continue;  // not the same monster here
        SharedEnemy& e = it->second;
        if (hosting_) {
            // A joiner reports only what it owns, or a copy that died in his game before the owner's: it is his now.
            if (e.owner != peer) {
                if (s.target != peer || !sh::coop::copy_died_first(s.health, e.state.health, e.lived)) continue;
                SH_LOG_INFO(GAME, "[COOP] %s (slot %d) died in player %d's game before player %d's: that game runs it",
                            s.chara.c_str(), s.slot, peer, e.owner);
                e.owner = peer;
                e.owner_since_ms = now;
            }
        } else {
            if (peer != 0) continue;
            if (s.target == local_index_ && e.owner != local_index_) take_over(e, s, now);
            e.owner = s.target;
            if (e.owner == local_index_) continue;  // this game runs it
        }
        if (s.health > e.state.health) e.health_rose = true;
        if (s.health > 0) e.lived = true;
        if (e.at_ms != 0 && (s.control != e.state.control || (s.anim_status >> 1) != (e.state.anim_status >> 1))) {
            e.changed_ms = now;
        }
        e.state = s;
        e.at_ms = now;
        if (hosting_) {
            // Passed on at once with the owner the host decided, not at its own next report: a copy in a third game
            // trails the owner by one hop less.
            net::EnemyState out = s;
            out.target = static_cast<std::uint8_t>(e.owner);
            forward.enemies.push_back(out);
        }
    }
    if (!forward.enemies.empty() && partners_.size() > 1) net_->broadcast(forward, tick());
}

// This player's attack struck a monster: every other game lands the same hit on its copy (the owner's copy is the
// one that counts), so everyone sees the blood, the reaction and the death; the host remembers who hurt it.
void Session::player_hit_hook(int slot, int attack, const std::int32_t* point, std::int32_t damage,
                              const std::int32_t* push) {
    Session& s = session();
    if (!s.playing() || slot < 1 || slot > gs::kNpcSlots) return;
    const int chara = gs::chara_id(slot);
    if (chara <= 0 || !is_enemy(chara)) return;
    net::EnemyHit h;
    h.slot = static_cast<std::uint8_t>(slot);
    h.chara = chara_name(chara);
    h.amount = std::clamp(damage, 0, 4096 * 4096);
    h.attack = std::clamp(attack, 0, 0xFFFF);
    h.player = static_cast<std::uint8_t>(s.local_index_);
    h.point = {point[0], point[1], point[2]};
    h.push = {push[0], push[1], push[2]};
    h.map = s.local_map();
    if (h.map.empty()) return;
    if (s.hosting_) {
        s.net_->broadcast(h, tick());
        s.note_hurt(slot, h.chara, s.local_index_);
    } else {
        s.net_->send(0, h, tick());
    }
    SH_LOG_INFO(GAME, "[COOP] this player hit %s (slot %d) for %d with attack %d", h.chara.c_str(), slot, h.amount,
                attack);
}

void Session::take_enemy_hit(int peer, const net::EnemyHit& h) {
    const int by = hosting_ ? peer : h.player;
    if (hosting_) {
        net::EnemyHit relayed = h;
        relayed.player = static_cast<std::uint8_t>(peer);
        net_->broadcast(relayed, tick(), peer);
    } else if (peer != 0) {
        return;
    }
    if (by == local_index_ || h.map != local_map()) return;
    const auto it = enemies_.find(h.slot);
    if (it == enemies_.end() || it->second.chara != h.chara) return;
    if (hosting_) note_hurt(h.slot, h.chara, by);
    const auto p = partners_.find(by);
    const WeaponSounds bank(p != partners_.end() ? p->second.weapon_bank : std::string());
    const std::int32_t before = gs::chara_health(h.slot);
    std::int32_t from[3] = {h.point[0], h.point[1], h.point[2]};
    if (p != partners_.end() && p->second.body.known()) {
        from[0] = p->second.body.newest().x;
        from[1] = p->second.body.newest().y;
        from[2] = p->second.body.newest().z;
    }
    PcCombat_RemoteStrike(h.slot, h.attack, h.point.data(), h.amount, h.push.data(), from);
    SH_LOG_INFO(GAME, "[COOP] player %d hit %s (slot %d, %s here) for %d with attack %d (health %d)", by,
                h.chara.c_str(), h.slot, it->second.owner == local_index_ ? "owned" : "a copy", h.amount, h.attack,
                before);
}

void Session::note_hurt(int slot, const std::string& chara, int player) {
    const auto it = enemies_.find(slot);
    if (it == enemies_.end() || it->second.chara != chara) return;
    it->second.hurt_by = player;
    it->second.hurt_ms = now_ms();
}

// Whom a monster goes for, as the host decides: of the living players on its map who play (one in a scene has no
// world running under him; under a menu the world goes on), the one with the lowest score by coop.json's
// monster_target (sh::coop::pick_target: the nearest, a wounded one and the one who hurt it lately counted nearer,
// with hysteresis), and never away from a player it holds. Its owner's game runs it (its AI only knows that game's
// player), so it goes for him.
void Session::pick_owner(SharedEnemy& e, const ent::Vec3& pos, std::uint64_t now) {
    const sh::coop::TargetRule& rule = rules().monster_target;
    // A monster killed stays with the game that killed it while its player is there: its death plays out there, while
    // a copy elsewhere (its script never told of the killing blow) would fight on in a new owner's game. One that
    // only hides its health (the Twinfeeler underground) changes hands again when it shows itself.
    if (e.at_ms != 0 && e.state.health > 0) e.lived = true;
    const bool pinned = e.lived && e.state.health <= 0 && e.at_ms != 0;
    const std::string map = local_map();
    const bool hurt_lately = e.hurt_by >= 0 && now - e.hurt_ms < static_cast<std::uint64_t>(rule.attacker_ms);
    std::vector<sh::coop::TargetCandidate> players;
    bool held = false;
    if (!dead_) {
        sh::coop::TargetCandidate c;
        c.player = 0;
        c.x = gs::chara_position(0).x;
        c.z = gs::chara_position(0).z;
        c.health = gs::chara_health(0);
        c.hurt_it = hurt_lately && e.hurt_by == 0;
        c.busy = in_scene();
        players.push_back(c);
        if (e.owner == 0) held = player_held();
    }
    for (const auto& [i, p] : partners_) {
        if (!p.alive || p.map != map || !p.body.known()) continue;
        const sh::coop::BodyState& b = p.body.newest();
        sh::coop::TargetCandidate c;
        c.player = i;
        c.x = b.x;
        c.z = b.z;
        c.health = p.health;
        c.hurt_it = hurt_lately && e.hurt_by == i;
        c.busy = (b.flags & net::player_flag::kInScene) != 0;
        players.push_back(c);
        if (i == e.owner) held = (b.flags & net::player_flag::kHeld) != 0;
    }
    if (pinned && std::any_of(players.begin(), players.end(),
                              [&](const sh::coop::TargetCandidate& c) { return c.player == e.owner; })) {
        return;
    }
    const int owner = sh::coop::pick_target(rule, pos.x, pos.z, players, e.owner, now - e.owner_since_ms, held);
    if (owner < 0 || owner == e.owner) return;
    SH_LOG_INFO(GAME, "[COOP] %s goes for player %d now (was %d)%s%s", e.chara.c_str(), owner, e.owner,
                owner == e.hurt_by && hurt_lately ? ", who hurt it" : "", e.state.alert ? ", hunting" : "");
    // The last report of the old owner says whether it hunted; one that is older says nothing any more.
    if (owner == local_index_ && e.at_ms != 0 && now - e.at_ms < static_cast<std::uint64_t>(rule.hunt_ms)) {
        take_over(e, e.state, now);
    }
    e.owner = owner;
    e.owner_since_ms = now;
}

// ---- death and revival --------------------------------------------------------------------------------------------

bool Session::player_died() {
    Session& s = session();
    if (!s.playing()) return false;
    s.on_death();
    for (const auto& [i, p] : s.partners_) {
        if (p.alive) return true;  // the others play on; this player waits for a save point
    }
    s.game_lost();
    return false;  // nobody is left: the game is over
}

void Session::on_death() {
    if (dead_) return;
    dead_ = true;
    watching_ = -1;
    died_ms_ = now_ms();
    (void)sh::input::touch::take_free_taps();  // taps of the play before do not switch whom he watches
    SH_LOG_INFO(GAME, "[COOP] this player is down");
    // Consumables lie where he fell for anyone to take (death_drops), weapons are kept with their rounds; story items
    // go to the nearest living player in this room, else the host.
    sh::game::SaveRecord& save = sh::game::save_record();
    const std::string map = local_map();
    const ent::Vec3 me = gs::chara_position(0);
    int heir = -1;
    std::int64_t best = INT64_MAX;
    for (const auto& [i, p] : partners_) {
        if (!p.alive || p.map != map || !p.body.known()) continue;
        const std::int64_t d = dist2(me.x, me.z, p.body.newest().x, p.body.newest().z);
        if (d < best) {
            best = d;
            heir = i;
        }
    }
    if (heir < 0 && !hosting_ && partners_.count(0) != 0 && partners_[0].alive) heir = 0;
    net::Drops left;
    left.request = true;
    left.map = map;
    left.x = me.x;
    left.y = me.y;
    left.z = me.z;
    // What he holds is read first: taking an item out closes its slot up, which would skip the one after it.
    std::vector<std::pair<int, int>> held;
    for (int slot = 0; slot < sh::game::SaveRecord::kItemSlots; ++slot) {
        const int item = save.items[slot].item;
        const int count = save.items[slot].count;
        if (item == 0xFF || item <= 0 || count <= 0) continue;
        held.emplace_back(item, count);
    }
    for (const auto& [item, count] : held) {
        const char* name = sh::ids::item_name(item);
        if (name == nullptr) continue;
        const ItemRole role = item_role(name);
        if (role == ItemRole::Consumable) {
            for (int k = 0; k < count; ++k) sh::inventory::game::take(item, 1);
            if (rules().death_drops)
                left.items.push_back({name, static_cast<std::uint16_t>(std::min(count, 0xFFFF)), 0});
        } else if (role == ItemRole::Story && heir >= 0) {
            for (int k = 0; k < count; ++k) sh::inventory::game::take(item, 1);
            net::Give g{static_cast<std::uint8_t>(local_index_), static_cast<std::uint8_t>(heir), name,
                        static_cast<std::uint16_t>(count)};
            if (hosting_) {
                net_->send(heir, g, tick());
            } else {
                net_->send(0, g, tick());
            }
        }
    }
    sh::inventory::game::tidy_live();
    if (!left.items.empty()) {
        if (hosting_) {
            place_drops(left);
        } else {
            net_->send(0, left, tick());
        }
    }
    const net::PlayerDown d{static_cast<std::uint8_t>(local_index_)};
    if (hosting_) {
        net_->broadcast(d, tick());
    } else {
        net_->send(0, d, tick());
    }
    notice("ui.coop.down");
}

// ---- what fallen players left lying --------------------------------------------------------------------------------

namespace {

constexpr int kDropPool = 64;  // CoopDrop00.. as gamedata/flags/game.json declares them; the first missing ends it

int drop_flag(int i) {
    char name[24];
    std::snprintf(name, sizeof(name), "CoopDrop%02d", i);
    return sh::ids::flag_number(name);
}

}  // namespace

void Session::take_drops(int peer, const net::Drops& d) {
    if (d.request) {
        if (hosting_) place_drops(d);
        return;
    }
    if (!hosting_ && peer == 0) add_drops(d);
}

// (Host) Each item gets a flag of the pool: one nobody's pickup holds, else the one of a pickup taken longest ago
// (cleared first: every game takes that before the new pickup shows, the flags and the drops go in order).
void Session::place_drops(net::Drops d) {
    d.request = false;
    std::set<int> given;  // the flags this call gave already
    for (net::DropItem& it : d.items) {
        int flag = 0;
        for (int i = 0; i < kDropPool && flag == 0; ++i) {
            const int f = drop_flag(i);
            if (f <= 0) break;
            const bool held = std::any_of(drops_.begin(), drops_.end(), [f](const Drop& x) { return x.flag == f; });
            if (!held && given.count(f) == 0 && !gs::event_flag(f)) flag = f;
        }
        for (const Drop& x : drops_) {
            if (flag == 0 && given.count(x.flag) == 0 && gs::event_flag(x.flag)) flag = x.flag;
        }
        if (flag <= 0) {
            SH_LOG_WARN(GAME, "[COOP] no CoopDrop flag left: %s x%d is lost", it.item.c_str(), it.count);
            continue;
        }
        std::erase_if(drops_, [flag](const Drop& x) { return x.flag == flag; });
        if (gs::event_flag(flag)) {
            gs::set_event_flag(flag, false);
            flag_out_.push_back({static_cast<std::uint32_t>(flag), false});
        }
        it.flag = static_cast<std::uint32_t>(flag);
        given.insert(flag);
    }
    std::erase_if(d.items, [](const net::DropItem& it) { return it.flag == 0; });
    if (d.items.empty()) return;
    net_->broadcast(d, tick());
    add_drops(d);
}

void Session::add_drops(const net::Drops& d) {
    // Several things lie a little apart around where he fell, so each can be faced and taken.
    constexpr double kApart = 0.4 * 4096;
    const std::size_t n = d.items.size();
    for (std::size_t k = 0; k < n; ++k) {
        const net::DropItem& it = d.items[k];
        Drop drop{d.map, it.item, it.count, d.x, d.y, d.z, static_cast<int>(it.flag)};
        if (n > 1) {
            const double a = 2.0 * 3.14159265358979 * static_cast<double>(k) / static_cast<double>(n);
            drop.x += static_cast<std::int32_t>(std::lround(kApart * std::cos(a)));
            drop.z += static_cast<std::int32_t>(std::lround(kApart * std::sin(a)));
        }
        std::erase_if(drops_, [&](const Drop& x) { return x.flag == drop.flag; });
        SH_LOG_INFO(GAME, "[COOP] %s x%d lies on %s at (%.2f, %.2f)", drop.item.c_str(), drop.count, drop.map.c_str(),
                    drop.x / 4096.0, drop.z / 4096.0);
        drops_.push_back(std::move(drop));
    }
}

// (Host) A player whose game came into the world gets what lies untaken, each where it lies.
void Session::send_drops(int peer) {
    int told = 0;
    for (const Drop& x : drops_) {
        if (gs::event_flag(x.flag)) continue;
        ++told;
        net::Drops d;
        d.map = x.map;
        d.x = x.x;
        d.y = x.y;
        d.z = x.z;
        d.items.push_back({x.item, static_cast<std::uint16_t>(x.count), static_cast<std::uint32_t>(x.flag)});
        net_->send(peer, d, tick());
    }
    if (told > 0) SH_LOG_INFO(GAME, "[COOP] player %d is told of %d things fallen players left", peer, told);
}

// The pickups of this map's drops, each made again whenever a map load emptied the registry.
void Session::drops_frame() {
    if (drops_.empty()) return;
    sh::world::PickupRegistry& reg = sh::world::pickups();
    const std::string map = local_map();
    if (map.empty() || reg.map() != map) return;
    for (Drop& x : drops_) {
        if (x.map != map || x.failed || gs::event_flag(x.flag)) continue;
        const std::string id = "coop_drop" + std::to_string(x.flag);
        if (reg.find(id) != nullptr) continue;
        sh::world::PickupSpec spec;
        spec.id = id;
        spec.owner = "silenthill";
        spec.item = x.item;
        const char* flag = sh::ids::flag_name(x.flag);
        spec.flag = flag != nullptr ? flag : "";
        spec.count = x.count;
        spec.position = {x.x, x.y, x.z};
        spec.ground = true;
        if (const Result<std::string> made = reg.create(spec); !made) {
            x.failed = true;
            SH_LOG_WARN(GAME, "[COOP] %s x%d cannot lie on %s: %s", x.item.c_str(), x.count, map.c_str(),
                        made.error().c_str());
        }
    }
}

std::vector<sh::coop::SavedDrop> Session::save_drops_hook() {
    std::vector<sh::coop::SavedDrop> out;
    const Session& s = session();
    if (!s.hosting_ || !s.playing()) return out;
    for (const Drop& x : s.drops_) {
        if (!gs::event_flag(x.flag)) out.push_back({x.map, x.item, x.count, x.x, x.y, x.z});
    }
    return out;
}

void Session::load_drops_hook(const std::vector<sh::coop::SavedDrop>& drops) {
    Session& s = session();
    if (!s.hosting_ || !s.playing()) return;
    s.drops_.clear();
    for (const sh::coop::SavedDrop& x : drops) {
        net::Drops d;
        d.map = x.map;
        d.x = x.x;
        d.y = x.y;
        d.z = x.z;
        d.items.push_back({x.item, static_cast<std::uint16_t>(std::clamp(x.count, 1, 0xFFFF)), 0});
        s.place_drops(d);
    }
    if (!drops.empty())
        SH_LOG_INFO(GAME, "[COOP] the save holds %d things fallen players left", static_cast<int>(drops.size()));
}

void Session::take_down(int peer, const net::PlayerDown& d) {
    const int who = hosting_ ? peer : d.player;
    if (hosting_) net_->broadcast(net::PlayerDown{static_cast<std::uint8_t>(peer)}, tick(), peer);
    if (const auto it = partners_.find(who); it != partners_.end()) {
        it->second.alive = false;
        notice("ui.coop.partner_down", it->second.name);
    }
    check_all_down();
}

// Everyone is down at once (the last living partner fell or left the session): the game is over for all.
void Session::check_all_down() {
    if (!dead_ || all_down_) return;
    for (const auto& [i, p] : partners_) {
        if (p.alive) return;
    }
    game_lost();
    SH_LOG_INFO(GAME, "[COOP] every player is down: the game is over for everyone");
    gs::set_sys_state_next(gs::SysState::GameOver);
}

void Session::take_revive(int peer, const net::Revive& r) {
    if (hosting_ && r.player != local_index_) {
        if (partners_.count(r.player) != 0) net_->send(r.player, r, tick());
        return;
    }
    (void)peer;
    if (!dead_) return;
    stop_watching();
    dead_ = false;
    watching_ = -1;
    sh::game::player().reset_state();
    const std::int64_t most = Gameplay_MaxHealthQ12();
    const auto health = static_cast<std::int32_t>(most * revive_health_percent_ / 100);
    gs::set_chara_health(0, health > 0 ? health : revive_health_percent_ * 4096);
    // His dying locked Harry's clips and controls for a game over that does not come: they are his again.
    Player_ControlUnfreeze(true);
    Player_AnimUnlock();
    clear_shot_lock();
    // He stands where his reviver stands, the two passing through each other until they step apart: when the reviver
    // is on this map (a place of another map could be inside a wall here); else he gets up where he fell.
    const std::string map = local_map();
    const bool reviver_here = std::any_of(partners_.begin(), partners_.end(), [&](const auto& entry) {
        const Partner& p = entry.second;
        return p.alive && p.map == map && p.body.known() && p.body.newest().map == map &&
               dist2(p.body.newest().x, p.body.newest().z, r.x, r.z) < static_cast<std::int64_t>(4096) * 4096;
    });
    if ((r.x != 0 || r.z != 0) && reviver_here) {
        gs::place_player(r.x, r.z, nullptr);
        gs::set_chara_rotation_y(0, r.yaw);
    }
    has_last_spot_ = false;
    watch_overlap(now_ms());
    notice("ui.coop.back");
    SH_LOG_INFO(GAME, "[COOP] revived at a save point, %s (%.2f, %.2f), health %.1f (%d%%)",
                reviver_here ? "where the reviver stands" : "where he fell: the reviver is on another map",
                r.x / 4096.0, r.z / 4096.0, gs::chara_health(0) / 4096.0, revive_health_percent_);
}

// ---- watching while out ------------------------------------------------------------------------------------------

bool Session::player_hidden() {
    const Session& s = session();
    return s.playing() && s.dead_ && s.watching_ >= 0;
}

// The living partners on this map, in their order: whom a dead player can watch.
std::vector<int> Session::watchable() const {
    std::vector<int> out;
    const std::string map = local_map();
    for (const auto& [i, p] : partners_) {
        if (p.alive && p.map == map && p.body.known()) out.push_back(i);
    }
    return out;
}

// A dead player's camera follows a living partner: his own (hidden) body goes where the partner is each frame, so
// the camera, the rooms and the fog follow as they follow the player. Left and right (or a click, a tap) pick the
// next partner. He starts watching once his death has played out.
void Session::spectate_frame(std::uint64_t now) {
    constexpr std::uint64_t kFallMs = 3000;
    view_inventory_frame();
    if (gs::game_state() != gs::GameState::InGame) return;
    if (watching_ < 0 && now - died_ms_ < kFallMs) return;
    const std::vector<int> list = watchable();
    if (list.empty()) {
        follow_to_map(now);
        watching_ = watching_ >= 0 ? kWatchingNobody : watching_;
        sh::coop::comms().watching = watching_ >= 0;
        return;
    }
    sh::coop::comms().watching = true;
    auto at = std::find(list.begin(), list.end(), watching_);
    if (at == list.end()) at = list.begin();
    const sh::game::PadState& pad = sh::game::session().game.pads[0];
    int step = 0;
    if ((pad.clicked & (gs::pad::kDpadRight | gs::pad::kStickRight)) != 0 ||
        sh::input::mouse_pointer().left_clicked()) {
        step = 1;
    }
    if ((pad.clicked & (gs::pad::kDpadLeft | gs::pad::kStickLeft)) != 0) step = -1;
    // A tap on the left part of the screen (the left arrow) goes back, anywhere else on.
    float tap_x = 0.5f;
    if (sh::input::touch::take_free_taps(&tap_x) > 0) step = tap_x < 0.35f ? -1 : 1;
    std::ptrdiff_t k = (at - list.begin()) + step;
    const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(list.size());
    k = ((k % n) + n) % n;
    bool switched = false;
    if (watching_ != list[static_cast<std::size_t>(k)]) {
        watching_ = list[static_cast<std::size_t>(k)];
        watched_view_.clear();
        watched_mode_ = 0;
        switched = true;
        SH_LOG_INFO(GAME, "[COOP] watching player %d (%s)", watching_, partners_.at(watching_).name.c_str());
    }
    if (camera_on_ != watching_) {  // also a pick by the coop_spectate command
        camera_on_ = watching_;
        switched = true;
    }
    const Partner& p = partners_.at(watching_);
    sh::coop::BodyState b;
    if (!p.body.sample(now, rules().interpolation_ms, b)) b = p.body.newest();
    const ent::Vec3 was = gs::chara_position(0);
    gs::set_chara_position(0, {b.x, b.y, b.z});
    gs::set_chara_rotation_y(0, b.yaw);
    // Until the watched player's own view arrives the camera that follows the body shows him: it is put there at
    // once on the first frame, on a switch and when he was placed elsewhere (a room or map of his), never flown.
    const double jx = static_cast<double>(b.x) - was.x, jz = static_cast<double>(b.z) - was.z;
    if (switched || jx * jx + jz * jz > static_cast<double>(kCameraSnapJump) * kCameraSnapJump) {
        gs::snap_camera_to_player();
        SH_LOG_INFO(GAME, "[COOP] the watching camera is put at player %d at once", watching_);
    }
}

// Every living player left this map (a scene that ended in a map load, a door): the one who is out goes along, through
// a map load of this map to the map of the partner he watched (else of the first living one), so he watches again
// there and is not left alone where nobody can revive him.
void Session::follow_to_map(std::uint64_t now) {
    constexpr std::uint64_t kEveryMs = 2000;
    if (gs::sys_state() != gs::SysState::Gameplay || now - follow_ms_ < kEveryMs) return;
    std::string target;
    if (const auto it = partners_.find(watching_); it != partners_.end() && it->second.alive) target = it->second.map;
    for (const auto& [i, p] : partners_) {
        if (target.empty() && p.alive && !p.map.empty()) target = p.map;
    }
    const int number = target.empty() || target == local_map() ? -1 : gs::map_find(target.c_str());
    if (number < 0) return;
    follow_ms_ = now;
    for (int e = 0; e < gs::map_event_count(); ++e) {
        const gs::MapEvent ev = gs::map_event(e);
        if (ev.sys_state != static_cast<int>(gs::SysState::LoadOverlay) || ev.map != number) continue;
        SH_LOG_INFO(GAME, "[COOP] nobody to watch on %s: this player follows the others to %s (event %d)",
                    local_map().c_str(), target.c_str(), e);
        gs::map_event_start(e);
        return;
    }
    SH_LOG_INFO(GAME, "[COOP] nobody to watch on %s and no way from it to %s", local_map().c_str(), target.c_str());
}

// The end of watching (a revive, the end of the game): his own camera, controls and inventory again.
void Session::stop_watching() {
    // An inventory open on the watched partner's items shows his own again (it is no longer only to look at).
    const bool was_viewing = viewing_;
    restore_view_inventory();
    if (was_viewing) screen_refresh_ = !sh::inventory::game::refresh_open_screen();
    sh::coop::comms().watching = false;
    watched_view_.clear();
    watched_mode_ = 0;
    sh::camera::clear_given_view();
}

// ---- the watched player's view ------------------------------------------------------------------------------------

namespace {

// This player's view as his game drew it last (this hook runs before the frame's update): the renderer's unrounded
// eye and rotation when it had them, its projection, and the kind of view.
sh::coop::ViewFrame own_view() {
    namespace cam = sh::camera;
    namespace vm = sh::coop::view_mode;
    sh::coop::ViewFrame f;
    const cam::Matrix& eye = cam::view_system().eye();
    const sh::math::capture::CameraTwin* twin = sh::math::capture::camera();
    for (std::size_t r = 0; r < 3; ++r) {
        // The twin's rotation is world to view, the eye's transposed.
        for (std::size_t c = 0; c < 3; ++c) {
            f.rotation[r * 3 + c] = twin != nullptr ? twin->rot[c * 3 + r] : eye.m[r][c] / 4096.0;
        }
        f.eye[r] = (twin != nullptr ? twin->eye[r] : static_cast<double>(eye.t[r])) * 16.0;
    }
    f.projection = cam::projection_now().h;
    const int style = g_PcAltCamApplied != 0 ? static_cast<int>(sh::input::camera_styles().style()) : 0;
    f.mode = static_cast<std::uint8_t>((style & vm::kStyleMask) |
                                       (sh::render::frame_state().fixed_camera != 0 ? vm::kFixedShot : 0) |
                                       (g_playerHeadHidden != 0 ? vm::kHeadHidden : 0));
    return f;
}

net::CameraView camera_message(int player, std::uint64_t now, const sh::coop::SharedView& v) {
    net::CameraView m;
    m.player = static_cast<std::uint8_t>(player);
    m.at_ms = static_cast<std::uint32_t>(now);
    m.eye = v.eye;
    m.rotation = v.rotation;
    m.projection = v.projection;
    m.mode = v.mode;
    return m;
}

// The scene every player watches whose text this game shows and the pages it turned (CameraView scene_event,
// scene_pages), packed to compare.
std::uint32_t scene_pages_of(bool shared, int event, int pages) {
    if (!shared || event < 0 || event >= net::kNoScene) return std::uint32_t{net::kNoScene} << 16;
    return (static_cast<std::uint32_t>(event) << 16) | static_cast<std::uint32_t>(std::clamp(pages, 0, 0xFFFF));
}

}  // namespace

// Whom this player watches, told to the host when it changes (the host keeps it himself).
void Session::tell_spectating() {
    const int target = dead_ && watching_ >= 0 && watching_ != kWatchingNobody ? watching_ : -1;
    if (target == spectate_sent_ || (target < 0 && spectate_sent_ == -2)) {
        if (spectate_sent_ == -2) spectate_sent_ = -1;
        return;
    }
    if (hosting_) {
        set_spectating(local_index_, target);
    } else if (!net_->send(0, net::Spectate{target < 0 ? net::kNobody : static_cast<std::uint8_t>(target)}, tick())) {
        return;
    }
    spectate_sent_ = target;
}

// (Host) `player` watches `target` now (-1: no one); each player watched is told who watches him.
void Session::set_spectating(int player, int target) {
    if (target < 0 || target >= net::kMaxPlayers) {
        spectating_.erase(player);
    } else {
        spectating_[player] = target;
    }
    send_watchers();
}

void Session::send_watchers() {
    std::map<int, std::uint16_t> masks;
    for (const auto& [who, target] : spectating_) {
        if (who >= 0 && who < net::kMaxPlayers) masks[target] |= static_cast<std::uint16_t>(1u << who);
    }
    const std::uint16_t own = masks.count(local_index_) != 0 ? masks[local_index_] : 0;
    if ((own & ~watchers_) != 0) view_sender_.restart();
    watchers_ = own;
    for (const auto& [index, p] : partners_) {
        const std::uint16_t mask = masks.count(index) != 0 ? masks[index] : 0;
        const auto sent = watchers_sent_.find(index);
        if (sent != watchers_sent_.end() ? sent->second == mask : mask == 0) continue;
        if (net_->send(index, net::Watchers{mask}, tick())) watchers_sent_[index] = mask;
    }
}

// While someone watches this player: his view, at most about 15 times a second and only when it moved, a cut at once.
// Nobody watching, nothing is sent.
void Session::view_frame(std::uint64_t now) {
    tell_spectating();
    if (hosting_) send_watchers();  // a watcher whose Watchers could not go out yet
    if (watchers_ == 0 || dead_ || gs::game_state() != gs::GameState::InGame) return;
    const sh::coop::SharedView v = sh::coop::quantize_view(own_view());
    // A page of the scene's text turned here: the watchers' text turns with it, so it goes at once and reliably.
    const std::uint32_t pages = scene_pages_of(scene_shared(), scene_ ? scene_->event : -1, scene_ ? scene_->pages : 0);
    if (pages != pages_sent_) view_sender_.restart();
    const sh::coop::ViewSender::Send what = view_sender_.frame(v, now);
    if (what == sh::coop::ViewSender::Send::Nothing) return;
    net::CameraView m = camera_message(local_index_, now, v);
    m.scene_event = static_cast<std::uint16_t>(pages >> 16);
    m.scene_pages = static_cast<std::uint16_t>(pages & 0xFFFF);
    pages_sent_ = pages;
    net::Message message;
    if (what == sh::coop::ViewSender::Send::Cut) {
        message.body = net::CameraCut{m};
        ++view_cuts_sent_;
    } else {
        message.body = m;
    }
    net_->send_own_to(watchers_, message.body, tick());
    ++views_sent_;
    view_bytes_sent_ += net::encode(message).size();
}

void Session::take_camera(int peer, const net::CameraView& v, bool cut, std::uint64_t now) {
    // A joiner speaks for himself; only the host's relays name another player.
    const int who = hosting_ || peer != 0 ? peer : v.player;
    if (who == local_index_) return;
    if (hosting_ && peer != 0) {
        net::CameraView relayed = v;
        relayed.player = static_cast<std::uint8_t>(peer);
        const auto sent = watchers_sent_.find(peer);
        const std::uint16_t others =
            sent != watchers_sent_.end() ? static_cast<std::uint16_t>(sent->second & ~(1u << local_index_)) : 0;
        if (others != 0) {
            if (cut) {
                net_->relay(peer, net::CameraCut{relayed}, tick(), others);
            } else {
                net_->relay(peer, relayed, tick(), others);
            }
        }
    }
    if (!dead_ || watching_ != who) return;
    // The scene's pages as of the newest view (an unreliable one may come after a later cut).
    WatchedPages& w = watched_pages_;
    if (w.player != who || static_cast<std::int32_t>(v.at_ms - w.at_ms) >= 0) {
        if (w.player == who && (w.event != v.scene_event || w.pages != v.scene_pages) &&
            v.scene_event != net::kNoScene) {
            SH_LOG_DEBUG(GAME, "[COOP] the watched player %d shows page %d of event %d", who, v.scene_pages,
                         v.scene_event);
        }
        w.player = who;
        w.event = v.scene_event;
        w.pages = v.scene_pages;
        w.at_ms = v.at_ms;
        w.heard_ms = now;
    }
    sh::coop::ViewSample sample;
    sample.at_ms = v.at_ms;
    sample.cut = cut;
    sample.view.eye = v.eye;
    sample.view.rotation = v.rotation;
    sample.view.projection = v.projection;
    sample.view.mode = v.mode;
    watched_view_.push(sample, now);
    ++views_taken_;
}

// After the cameras of a world frame ran: a player who is out sees the view of the partner he watches, as that
// partner's game drew it a moment ago (his own camera, which followed the partner's body, is replaced whole).
void Session::final_view_hook() {
    Session& s = session();
    sh::coop::ViewFrame f;
    if (!s.playing() || !s.dead_ || s.watching_ < 0 || s.watching_ == kWatchingNobody ||
        sh::devtools::free_camera_on() || !s.watched_view_.sample(now_ms(), f)) {
        s.watched_mode_ = 0;
        return;
    }
    sh::camera::Matrix eye;
    double eye_geometry[3];
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) {
            const double q12 = std::clamp(f.rotation[r * 3 + c] * 4096.0, -32768.0, 32767.0);
            eye.m[r][c] = static_cast<std::int16_t>(std::lround(q12));
        }
        eye_geometry[r] = f.eye[r] / 16.0;
        eye.t[r] = static_cast<std::int32_t>(std::lround(eye_geometry[r]));
    }
    sh::camera::give_view(eye, f.rotation.data(), eye_geometry, static_cast<std::int16_t>(std::lround(f.projection)));
    sh::render::frame_state().fixed_camera = (f.mode & sh::coop::view_mode::kFixedShot) != 0 ? 1 : 0;
    s.watched_mode_ = f.mode;
}

bool Session::view_given_hook() {
    const Session& s = session();
    return s.playing() && s.dead_ && s.watching_ >= 0 && s.watching_ != kWatchingNobody && s.watched_view_.known();
}

bool Session::watched_aim_hook(int* style, bool* aiming, bool* gun) {
    const Session& s = session();
    if (!s.playing() || !s.dead_ || s.watching_ < 0 || s.watching_ == kWatchingNobody) return false;
    const auto it = s.partners_.find(s.watching_);
    if (it == s.partners_.end()) return false;
    // The style of the view drawn (0 while his view is the game's own, a scene's say): no mark then, as on his screen.
    *style = s.watched_mode_ & sh::coop::view_mode::kStyleMask;
    *aiming = (it->second.flags & net::player_flag::kAiming) != 0;
    const sh::items::ItemLibrary* library = sh::inventory::item_catalog().library();
    const int item = it->second.held.empty() ? 0 : sh::ids::item_number(it->second.held.c_str());
    const sh::items::WeaponDef* weapon = library != nullptr && item > 0 ? library->weapon_of_item(item) : nullptr;
    *gun = weapon != nullptr && weapon->cls == "gun";
    return true;
}

// ---- the watched partner's inventory, to look at ------------------------------------------------------------------

// A player who is out opens the inventory: it shows the items of the partner he watches (the host knows every
// player's, and passes them on), and none can be picked. His own come back when the screen is left.
void Session::inventory_view_hook(bool open) {
    Session& s = session();
    if (!s.playing()) return;
    if (!open) {
        s.restore_view_inventory();
        return;
    }
    if (!s.dead_ || s.watching_ < 0 || s.viewing_) return;
    const auto it = s.partners_.find(s.watching_);
    if (it == s.partners_.end()) return;
    sh::game::SaveRecord& save = sh::game::save_record();
    s.viewing_ = true;
    s.view_kept_.assign(std::begin(save.items), std::end(save.items));
    s.view_kept_count_ = save.slot_count;
    s.view_kept_weapon_ = save.equipped_weapon;
    for (sh::game::SaveItem& item : save.items) item = sh::game::SaveItem{0xFF, 0, 0, 0};
    int slot = 0;
    for (const net::KitEntry& k : it->second.items) {
        const int id = sh::ids::item_number(k.item.c_str());
        if (id <= 0 || slot >= save.slot_count) continue;
        save.items[slot].item = id;
        save.items[slot].count = k.count;
        ++slot;
    }
    save.equipped_weapon = 0;
    sh::inventory::game::tidy_live();
    SH_LOG_INFO(GAME, "[COOP] looking at the inventory of player %d (%s): %d items", s.watching_,
                it->second.name.c_str(), slot);
}

bool Session::inventory_view_only_hook() {
    const Session& s = session();
    return s.playing() && s.viewing_;
}

void Session::restore_view_inventory() {
    if (!viewing_) return;
    viewing_ = false;
    sh::game::SaveRecord& save = sh::game::save_record();
    for (std::size_t i = 0; i < view_kept_.size() && i < std::size(save.items); ++i) save.items[i] = view_kept_[i];
    save.slot_count = view_kept_count_;
    save.equipped_weapon = view_kept_weapon_;
    view_kept_.clear();
    sh::inventory::game::tidy_live();
    SH_LOG_INFO(GAME, "[COOP] own inventory back");
}

// A screen left some other way than the inventory's own exit (a map opened from it and closed into the game): his own
// items come back.
void Session::view_inventory_frame() {
    if (!viewing_) return;
    const gs::GameState g = gs::game_state();
    if (g != gs::GameState::InventoryScreen && g != gs::GameState::PaperMapScreen &&
        g != gs::GameState::OptionScreen) {
        restore_view_inventory();
    }
}

// ---- the overlay: who is where ------------------------------------------------------------------------------------

void Session::draw_overlay() {
    Session& s = session();
    // Nothing of the session is drawn over a movie: names, pings and notices wait until it is over.
    if (!s.playing() || sh::fmv::movie_playing()) return;
    s.overlay();
    s.comms_overlay();
}

namespace {

// A microphone, `size` high with its top left at x, y: the capsule, the holder round it, the stand and its foot.
void mic_mark(float x, float y, float size, const sh::overlay::Color& c) {
    sh::overlay::Overlay& o = sh::overlay::overlay();
    constexpr auto kPicture = sh::overlay::Space::Picture;
    const float u = size / 8.f;
    const float w = std::max(1.f, u * 0.7f);
    o.rect(kPicture, {x + 2.f * u, y + 0.5f * u, 2.f * u, 4.f * u}, c);
    o.line(kPicture, x + 1.f * u, y + 3.f * u, x + 1.f * u, y + 4.5f * u, w, c);
    o.line(kPicture, x + 5.f * u, y + 3.f * u, x + 5.f * u, y + 4.5f * u, w, c);
    o.line(kPicture, x + 1.f * u, y + 4.5f * u, x + 3.f * u, y + 5.8f * u, w, c);
    o.line(kPicture, x + 5.f * u, y + 4.5f * u, x + 3.f * u, y + 5.8f * u, w, c);
    o.line(kPicture, x + 3.f * u, y + 5.8f * u, x + 3.f * u, y + 7.2f * u, w, c);
    o.line(kPicture, x + 1.5f * u, y + 7.4f * u, x + 4.5f * u, y + 7.4f * u, w, c);
}

// A text of the interface with a player's name in it.
std::string with_name(const char* key, const std::string& name) {
    std::string line = sh::i18n::ui_text(key);
    if (const std::size_t at = line.find("{name}"); at != std::string::npos) line.replace(at, 6, name);
    return line;
}

// A text of the interface with a count of milliseconds in it ("{ms}").
std::string with_ms(const char* key, int ms) {
    std::string line = sh::i18n::ui_text(key);
    if (const std::size_t at = line.find("{ms}"); at != std::string::npos) line.replace(at, 4, std::to_string(ms));
    return line;
}

}  // namespace

sh::overlay::Color character_colour(const std::string& character, float alpha) {
    // The hue of the tip of the character's map arrow (the game's arrow is blue at the tip), light enough to read.
    const sh::coop::Playable* p = rules().playable(character);
    const float hue = std::fmod(240.0f + (p != nullptr ? p->map_hue : 0.0f), 360.0f) / 60.0f;
    const float x = 1.0f - std::fabs(std::fmod(hue, 2.0f) - 1.0f);
    float c[3] = {0.0f, 0.0f, 0.0f};
    static constexpr int kOrder[6][2] = {{0, 1}, {1, 0}, {1, 2}, {2, 1}, {2, 0}, {0, 2}};
    const int sector = std::min(5, static_cast<int>(hue));
    c[kOrder[sector][0]] = 1.0f;
    c[kOrder[sector][1]] = x;
    constexpr float kWhite = 0.55f;  // mixed with white: a pastel of the hue
    return {kWhite + (1.0f - kWhite) * c[0], kWhite + (1.0f - kWhite) * c[1], kWhite + (1.0f - kWhite) * c[2], alpha};
}

void Session::overlay() {
    sh::overlay::Overlay& o = sh::overlay::overlay();
    const float w = o.width(), h = o.height();
    if (w <= 0.f || h <= 0.f) return;
    const float px = std::max(12.f, h / 36.f);
    // A centred line wrapped to most of the screen's width; returns the y under it.
    auto centred = [&](const std::string& line, float size, float top, const sh::overlay::Color& c) {
        std::vector<std::string> lines = sh::hud::overlay_text().wrap(line, size, w * 0.9f);
        if (lines.empty()) lines.push_back(line);
        for (const std::string& l : lines) {
            sh::hud::overlay_text().draw(l, size, w * 0.5f, top, c, sh::hud::TextAlign::Centre);
            top += size * 1.2f;
        }
        return top;
    };
    constexpr std::uint64_t kNoticeShownMs = 4000;
    // The host is silent: this game plays on, and a band at the top says so with the seconds left before it goes back
    // to the title; it takes no input and leaves the middle of the screen free.
    if (host_lost_ms_ != 0 && static_cast<int>(gs::game_state()) > static_cast<int>(gs::GameState::MainMenu)) {
        std::string line = sh::i18n::ui_text("ui.coop.host_lost");
        if (const std::size_t at = line.find("{seconds}"); at != std::string::npos) {
            line.replace(at, 9, std::to_string(host_seconds_left_));
        }
        const float size = px * 0.8f;
        const float width = std::min(w * 0.6f, sh::hud::overlay_text().measure(line, size).width + size * 2.f);
        std::vector<std::string> lines = sh::hud::overlay_text().wrap(line, size, width - size);
        if (lines.empty()) lines.push_back(line);
        float top = px * 0.5f;
        o.rect(sh::overlay::Space::Picture,
               {(w - width) * 0.5f, top - size * 0.3f, width, size * (1.2f * static_cast<float>(lines.size()) + 0.6f)},
               {0.f, 0.f, 0.f, 0.55f});
        for (const std::string& l : lines) {
            sh::hud::overlay_text().draw(l, size, w * 0.5f, top, {0.95f, 0.9f, 0.75f, 1.f}, sh::hud::TextAlign::Centre);
            top += size * 1.2f;
        }
    }
    // The game over of a game everyone lost is the original's screen alone.
    if (!in_play() || gs::game_state() != gs::GameState::InGame || gs::sys_state() == gs::SysState::GameOver) return;
    if (dead_ && watching_ >= 0) {
        const auto it = partners_.find(watching_);
        const bool someone = it != partners_.end() && watching_ != kWatchingNobody;
        const std::string first =
            someone ? with_name("ui.coop.spectate.watching", it->second.name) : sh::i18n::ui_text("ui.coop.spectate.nobody");
        // In a scene or under its text the line goes to the top, clear of the scene's subtitles, with its name only.
        const bool scene = gs::sys_state() != gs::SysState::Gameplay;
        const float y = scene ? px * 0.6f : h * 0.86f;
        const sh::overlay::Color c =
            someone ? character_colour(it->second.character, 0.95f) : sh::overlay::Color{0.85f, 0.85f, 0.85f, 0.9f};
        const float below = centred(first, px, y, c);
        // Arrows at the sides: a tap on the left one goes back, on the right one (or anywhere else) on.
        if (someone && watchable().size() > 1 && !scene) {
            const sh::overlay::Color arrow{0.9f, 0.9f, 0.9f, 0.85f};
            sh::hud::overlay_text().draw("<", px * 2.0f, w * 0.1f, y - px * 0.5f, arrow, sh::hud::TextAlign::Centre);
            sh::hud::overlay_text().draw(">", px * 2.0f, w * 0.9f, y - px * 0.5f, arrow, sh::hud::TextAlign::Centre);
        }
        // While the notice of the fall is up it already says how to come back.
        const bool noticed = !notice_text_.empty() && now_ms() - notice_ms_ < kNoticeShownMs;
        std::string second = noticed ? std::string() : std::string(sh::i18n::ui_text("ui.coop.spectate.revive"));
        if (someone && watchable().size() > 1) {
            const bool touch = sh::input::touch::controls_enabled() && sh::input::last_device() != sh::input::LastDevice::Pad;
            second += (second.empty() ? "" : "   ") +
                      std::string(sh::i18n::ui_text(touch ? "ui.coop.spectate.switch_touch" : "ui.coop.spectate.switch"));
        }
        if (!second.empty() && !scene) centred(second, px * 0.7f, below, {0.8f, 0.8f, 0.8f, 0.8f});
    }
    const std::string map = local_map();
    const sh::overlay::Rect pic = o.frame().picture;
    // The name marks of this frame, drawn once every partner's place is known (stack_marks).
    struct Mark {
        MarkLabel label;
        sh::overlay::Color colour;
        bool talking = false;
        float text_width = 0.f;
    };
    std::vector<Mark> marks;
    // Every player of the session in seat order, this one too, the same list on every machine: the host marked as
    // such, the others with their round trip to the host (a dash while unknown), a speaker beside whoever is heard.
    {
        float row = px * 0.6f;
        const std::string host_mark = "(" + std::string(sh::i18n::ui_text("ui.coop.lobby.host")) + ")";
        std::vector<int> seats{local_index_};
        for (const auto& [i, p] : partners_) seats.push_back(i);
        std::sort(seats.begin(), seats.end());
        for (const int i : seats) {
            const bool self = i == local_index_;
            const Partner* p = self ? nullptr : &partners_.at(i);
            const std::string name = self ? name_of(i) : p->name;
            char line[160];
            if (!self && !(p->map == map && p->body.known())) {
                std::snprintf(
                    line, sizeof(line), "%s: %s", name.c_str(),
                    p->map.empty() ? sh::i18n::ui_text("ui.coop.connecting") : sh::i18n::ui_text("ui.coop.elsewhere"));
            } else {
                const bool alive = self ? !dead_ : p->alive;
                std::snprintf(line, sizeof(line), "%s%s", name.c_str(),
                              alive ? "" : sh::i18n::ui_text("ui.coop.down_mark"));
            }
            const sh::overlay::Color text =
                self ? sh::overlay::Color{1.f, 1.f, 1.f, 0.9f} : sh::overlay::Color{0.85f, 0.85f, 0.85f, 0.8f};
            sh::hud::overlay_text().draw(line, px * 0.8f, px * 0.6f, row, text);
            float after = px * 0.6f + sh::hud::overlay_text().measure(line, px * 0.8f).width + px * 0.4f;
            const int ping = ping_of(i);
            const std::string ms = i == 0      ? host_mark
                                   : ping >= 0 ? with_ms("ui.coop.ping.short", ping)
                                               : std::string("-");
            const sh::overlay::Color ms_colour =
                i == 0 ? sh::overlay::Color{0.45f, 0.9f, 0.45f, 0.9f} : sh::overlay::Color{0.7f, 0.7f, 0.7f, 0.75f};
            sh::hud::overlay_text().draw(ms, px * 0.65f, after, row + px * 0.1f, ms_colour);
            after += sh::hud::overlay_text().measure(ms, px * 0.65f).width + px * 0.3f;
            const bool talking = self ? voice_transmitting() : voice_talking(i);
            if (talking) mic_mark(after, row, px * 0.8f, character_colour(self ? character_ : p->character, 0.95f));
            row += px;
        }
    }
    for (const auto& [i, p] : partners_) {
        const bool here = p.map == map && p.body.known();
        // The partner watched is seen through his own eyes: he has no marker over himself.
        if (!here || gs::sys_state() != gs::SysState::Gameplay || (dead_ && watching_ == i)) continue;
        // The marker just over the partner's head as his body was drawn this frame, through that frame's camera
        // (draw_partner_bodies); a body not drawn lately has none.
        constexpr std::uint64_t kMarkerFreshMs = 200;
        const Partner::Marker& mk = p.marker;
        if (mk.at_ms == 0 || now_ms() - mk.at_ms > kMarkerFreshMs) continue;
        // Only near, and only in the same room: the rooms of one map sit at unrelated places, so a marker of another
        // room would float through the walls of this one.
        constexpr std::int64_t kMarkerRange = 50 * 4096;
        const ent::Vec3 me = gs::chara_position(0);
        if (dist2(me.x, me.z, mk.x, mk.z) > kMarkerRange * kMarkerRange) continue;
        if (sh::maps::map_runtime().room_at(me.x, me.z) != sh::maps::map_runtime().room_at(mk.x, mk.z)) continue;
        const double* v = mk.view;
        if (v[2] <= 16.0 || mk.h <= 0.f) continue;
        const float* rect = sh::render::published().world_ortho_rect;
        if (rect[1] == rect[0] || rect[3] == rect[2]) continue;
        const double fx = (mk.h * v[0] / v[2] + mk.ofs_x - rect[0]) / (rect[1] - rect[0]);
        const double fy = (mk.h * v[1] / v[2] + mk.ofs_y - rect[2]) / (rect[3] - rect[2]);
        const float x = static_cast<float>(pic.x + fx * pic.w), y = static_cast<float>(pic.y + fy * pic.h);
        if (x < 0.f || x > w || y < 0.f || y > h) continue;
        const sh::overlay::Color c =
            p.alive ? character_colour(p.character, 0.9f) : sh::overlay::Color{0.9f, 0.3f, 0.3f, 0.9f};
        o.quad(sh::overlay::Space::Picture, {x - px * 0.15f, y - px * 0.15f, px * 0.3f, px * 0.3f}, c);
        const sh::hud::TextExtent size = sh::hud::overlay_text().measure(p.name, px * 0.7f);
        // Room for the speaker beside a name, so a stacked name does not cover it either.
        const float speaker = voice_talking(i) ? px * 1.1f : 0.f;
        marks.push_back({MarkLabel{i, x + speaker * 0.5f, y - px, size.width + speaker, size.height}, c, speaker > 0.f,
                         size.width});
    }
    // Names that would cover each other (partners in one spot) stand one above another, in the players' order.
    std::vector<MarkLabel> labels;
    for (const Mark& m : marks) labels.push_back(m.label);
    stack_marks(labels, px * 0.1f);
    for (const MarkLabel& l : labels) {
        const auto m =
            std::find_if(marks.begin(), marks.end(), [&](const Mark& k) { return k.label.player == l.player; });
        const float x = l.x - (m->talking ? px * 0.55f : 0.f);
        sh::hud::overlay_text().draw(partners_.at(l.player).name, px * 0.7f, x, l.top, m->colour,
                                     sh::hud::TextAlign::Centre);
        if (m->talking) voice_mark(x + m->text_width * 0.5f + px * 0.2f, l.top, px * 0.7f, m->colour);
    }
}

// ---- what a player's body does: sounds, gun flashes, bullet marks ---------------------------------------------------

namespace {

constexpr std::size_t kMaxEffectsQueued = 64;
// Effect::sound_flags: a footstep's request (the placement fades by distance).
constexpr std::uint8_t kSoundStep = 0x80;

}  // namespace

void Session::player_sound_hook(int sound, int volume, int pitch, int flags, bool step) {
    Session& s = session();
    if (!s.playing() || sound <= 0 || sound > 0xFFFF || s.effects_out_.size() >= kMaxEffectsQueued) return;
    net::Effect e;
    e.kind = net::EffectKind::Sound;
    e.sound = static_cast<std::uint16_t>(sound);
    e.volume = static_cast<std::uint8_t>(std::clamp(volume, 0, 255));
    e.pitch = static_cast<std::int8_t>(std::clamp(pitch, -128, 127));
    e.sound_flags = static_cast<std::uint8_t>((flags & 0x7) | (step ? kSoundStep : 0));
    s.effects_out_.push_back(e);
}

void Session::door_opened_hook(const char* sound) {
    Session& s = session();
    if (!s.playing() || sound == nullptr || *sound == '\0' || s.effects_out_.size() >= kMaxEffectsQueued) return;
    net::Effect e;
    e.kind = net::EffectKind::Door;
    e.name = sound;
    s.effects_out_.push_back(e);
}

void Session::player_flash_hook(int attack, int yaw, int pitch) {
    Session& s = session();
    if (!s.playing() || s.effects_out_.size() >= kMaxEffectsQueued) return;
    net::Effect e;
    e.kind = net::EffectKind::Flash;
    e.attack = attack;
    e.yaw = static_cast<std::int16_t>(yaw);
    e.aim_pitch = static_cast<std::int16_t>(pitch);
    s.effects_out_.push_back(e);
}

void Session::player_bullet_mark_hook(const std::int32_t* point, const std::int32_t* direction,
                                      const std::int32_t* origin) {
    Session& s = session();
    if (!s.playing() || s.effects_out_.size() >= kMaxEffectsQueued) return;
    net::Effect e;
    e.kind = net::EffectKind::Decal;
    for (int c = 0; c < 3; ++c) {
        e.point[static_cast<std::size_t>(c)] = point[c];
        e.direction[static_cast<std::size_t>(c)] = direction[c];
        e.origin[static_cast<std::size_t>(c)] = origin[c];
    }
    s.effects_out_.push_back(e);
}

void Session::effects_frame() {
    if (effects_out_.empty()) return;
    net::Effects m;
    m.player = static_cast<std::uint8_t>(local_index_);
    m.map = local_map();
    m.weapon_bank = sh::audio::weapon_bank();
    if (m.map.empty()) {
        effects_out_.clear();
        return;
    }
    for (std::size_t at = 0; at < effects_out_.size(); at += net::kMaxEffects) {
        const std::size_t n = std::min<std::size_t>(effects_out_.size() - at, net::kMaxEffects);
        m.effects.assign(effects_out_.begin() + static_cast<std::ptrdiff_t>(at),
                         effects_out_.begin() + static_cast<std::ptrdiff_t>(at + n));
        if (hosting_) {
            net_->broadcast(m, tick());
        } else {
            net_->send(0, m, tick());
        }
    }
    effects_out_.clear();
}

// A partner's shot, swing or step, where this game draws his body: the same sound placed by distance and side, his
// gun's flash in his hand and the mark his bullet left on the wall.
void Session::take_effects(int peer, const net::Effects& m) {
    const int who = hosting_ ? peer : m.player;
    if (hosting_) {
        net::Effects relayed = m;
        relayed.player = static_cast<std::uint8_t>(peer);
        net_->broadcast(relayed, tick(), peer);
    } else if (peer != 0) {
        return;
    }
    if (who == local_index_) return;
    const auto it = partners_.find(who);
    if (it == partners_.end()) return;
    it->second.weapon_bank = m.weapon_bank;
    if (m.map != local_map() || !in_play() || !it->second.body.known()) return;
    sh::coop::BodyState b;
    if (!it->second.body.sample(now_ms(), rules().interpolation_ms, b)) b = it->second.body.newest();
    const std::int32_t at[3] = {b.x, b.y, b.z};
    int flashes = 0, marks = 0, sounds = 0;
    // His weapon's sounds are tones of his weapon's bank, not of the one this game holds for its own weapon.
    const WeaponSounds bank(it->second.weapon_bank);
    for (const net::Effect& e : m.effects) {
        switch (e.kind) {
            case net::EffectKind::Sound:
                if ((e.sound_flags & kSoundStep) != 0) {
                    Sfx_WithPitchPlay(e.sound, at, e.volume, e.pitch);
                } else {
                    Sfx_WithFlagsAndPitchPlay(e.sound, at, e.volume, e.sound_flags & 0x7, e.pitch);
                }
                ++sounds;
                break;
            case net::EffectKind::Flash:
                if (who >= 0 && who < static_cast<int>(puppets().size())) {
                    Combat_WeaponEffectSpawn(e.attack, e.yaw, e.aim_pitch,
                                             puppets()[static_cast<std::size_t>(who)].data());
                }
                ++flashes;
                break;
            case net::EffectKind::Door: {
                // Whole near the door, fading evenly to nothing at door_sound_silent; the engine places it left or
                // right of this player, its own distance fade left out.
                const sh::coop::Rules& r = rules();
                const ent::Vec3 me = gs::chara_position(0);
                const double d = std::sqrt(static_cast<double>(dist2(me.x, me.z, b.x, b.z)));
                const double share = std::clamp(
                    (r.door_sound_silent - d) / static_cast<double>(r.door_sound_silent - r.door_sound_full), 0.0, 1.0);
                const int volume = static_cast<int>(std::lround(255.0 * share));
                const int number = sh::ids::sound_number(e.name.c_str());
                SH_LOG_INFO(GAME, "[COOP] player %d opened a door (%s) %.1f m away: volume %d", who, e.name.c_str(),
                            d / 4096.0, volume);
                constexpr std::int32_t kNoDistance = 1 << 1;
                if (number > 0 && volume > 0) Sfx_WithFlagsAndPitchPlay(number, at, volume, kNoDistance, 0);
                ++sounds;
                break;
            }
            case net::EffectKind::Decal:
                sh::render::bullet_decal_add({e.point[0], e.point[1], e.point[2]},
                                             {e.direction[0], e.direction[1], e.direction[2]},
                                             {e.origin[0], e.origin[1], e.origin[2]});
                ++marks;
                break;
        }
    }
    if (flashes + marks > 0) {
        SH_LOG_INFO(GAME, "[COOP] player %d shot: %d flash, %d bullet marks, %d sounds (bank %s) at (%.2f, %.2f)", who,
                    flashes, marks, sounds, m.weapon_bank.c_str(), b.x / 4096.0, b.z / 4096.0);
    } else {
        SH_LOG_DEBUG(GAME, "[COOP] player %d: %d sounds (bank %s)", who, sounds, m.weapon_bank.c_str());
    }
}

// ---- friendly fire ------------------------------------------------------------------------------------------------

namespace {
constexpr std::uint64_t kBlowMs = 500;  // how long a partner's blow waits for Harry's damage script to react to it
}  // namespace

// The stretch this player's shot or swing passed through: a partner standing in it is hurt, when the host allows it.
// Aiming never takes a partner for a target: only what the weapon really passes through counts.
void Session::player_strike_hook(const std::int32_t* from, const std::int32_t* offset, std::int32_t damage,
                                 int attack) {
    Session& s = session();
    if (!s.playing() || !s.friendly_fire_ || s.dead_ || damage <= 0) return;
    // An enemy takes the attack's power whole; a partner a share of it (a handgun shot's power is all his health).
    damage = static_cast<std::int32_t>(static_cast<std::int64_t>(damage) * s.friendly_fire_percent_ / 100);
    if (damage <= 0) return;
    constexpr std::int32_t kHeight = 7168;  // 1.75 m: a body from the feet up (+Y is down)
    constexpr std::uint64_t kOncePerMs = 300;  // a swing's steps or a burst of pellets hurt him once
    const double reach = static_cast<double>(rules().player_radius) + 410.0;
    const double ox = offset[0], oy = offset[1], oz = offset[2];
    const double flat = ox * ox + oz * oz;
    const std::string map = s.local_map();
    const std::uint64_t now = now_ms();
    // A shot stops in the first body in its way: of the partners it reaches, only the nearest along it is hurt.
    int hit = -1;
    double hit_t = 2.0, hit_y = 0.0;
    for (auto& [i, p] : s.partners_) {
        if (!p.alive || p.map != map || !p.body.known() || now - p.struck_ms < kOncePerMs) continue;
        sh::coop::BodyState b;
        if (!p.body.sample(now, rules().interpolation_ms, b)) b = p.body.newest();
        double t = 0.0;
        if (flat > 1.0) t = std::clamp(((b.x - from[0]) * ox + (b.z - from[2]) * oz) / flat, 0.0, 1.0);
        const double dx = from[0] + ox * t - b.x, dz = from[2] + oz * t - b.z;
        const double y = from[1] + oy * t;
        if (dx * dx + dz * dz > reach * reach || y < b.y - kHeight || y > b.y + 410) {
            if (dx * dx + dz * dz < 4.0 * reach * reach) {
                SH_LOG_DEBUG(GAME, "[COOP] friendly fire: this player's attack %d passed %.2f m beside player %d (%s)",
                             attack, std::sqrt(dx * dx + dz * dz) / 4096.0, i, p.name.c_str());
            }
            continue;
        }
        if (t < hit_t) {
            hit = i;
            hit_t = t;
            hit_y = y;
        }
    }
    if (hit < 0) return;
    Partner& p = s.partners_.at(hit);
    p.struck_ms = now;
    net::PlayerHit h{static_cast<std::uint8_t>(hit), damage, attack, static_cast<std::uint8_t>(s.local_index_)};
    h.point = {static_cast<std::int32_t>(from[0] + ox * hit_t), static_cast<std::int32_t>(hit_y),
               static_cast<std::int32_t>(from[2] + oz * hit_t)};
    if (s.hosting_ || hit == 0) {
        s.net_->send(hit, h, tick());
    } else {
        s.net_->send(0, h, tick());
    }
    // Here he is no character: the weapon's impact sound and his blood where it struck him.
    PcCombat_PartnerStruck(attack, h.point.data());
    SH_LOG_INFO(GAME, "[COOP] friendly fire: this player's attack %d hit player %d (%s) for %d at (%.2f, %.2f, %.2f)",
                attack, hit, p.name.c_str(), damage, h.point[0] / 4096.0, h.point[1] / 4096.0, h.point[2] / 4096.0);
}

// A partner's blow lands as a monster's would: the damage through Harry's own damage script (his flinch, his cry,
// the difficulty's share), the blood where it struck and the impact sound of the partner's weapon.
void Session::take_player_hit(int peer, const net::PlayerHit& h) {
    if (h.amount == 0) {
        take_player_struck(peer, h);
        return;
    }
    const int by = hosting_ ? peer : h.attacker_slot;
    if (hosting_ && h.player != local_index_) {
        if (partners_.count(h.player) == 0) return;
        net::PlayerHit relayed = h;
        relayed.attacker_slot = static_cast<std::uint8_t>(peer);
        net_->send(h.player, relayed, tick());
        return;
    }
    if (h.player != local_index_ || !friendly_fire_ || dead_ || h.amount <= 0) return;
    const std::int32_t health = gs::chara_health(0);
    if (health <= 0) return;
    const auto p = partners_.find(by);
    // He faces the way he struck: the side Harry is hit from.
    blow_yaw_ = p != partners_.end() && p->second.body.known() ? (p->second.body.newest().yaw & 0xFFF)
                                                               : ((gs::chara_rotation(0).y + 2048) & 0xFFF);
    blow_ms_ = now_ms();
    const std::int32_t no_push[3] = {0, 0, 0};
    {
        const WeaponSounds bank(p != partners_.end() ? p->second.weapon_bank : std::string());
        PcCombat_RemoteStrike(0, h.attack, h.point.data(), std::min(h.amount, 1000 * 4096), no_push, nullptr);
    }
    SH_LOG_INFO(GAME, "[COOP] friendly fire: hit by player %d (attack %d) for %d (health %d before)", by, h.attack,
                h.amount, health);
}

// A monster struck this player: the partners show the blood and the impact of its attack where his body is drawn (a
// PlayerHit of no damage that names him; the host passes it on to the others).
void Session::player_struck_hook(int attack, const std::int32_t* point) {
    Session& s = session();
    if (!s.playing() || s.dead_ || s.partners_.empty()) return;
    net::PlayerHit h{static_cast<std::uint8_t>(s.local_index_), 0, attack, 0};
    h.point = {point[0], point[1], point[2]};
    if (s.hosting_) {
        s.net_->broadcast(h, tick());
    } else {
        s.net_->send(0, h, tick());
    }
    SH_LOG_INFO(GAME, "[COOP] a monster's attack %d struck this player: the partners see it", attack);
}

void Session::take_player_struck(int peer, const net::PlayerHit& h) {
    const int who = hosting_ ? peer : h.player;
    if (hosting_) {
        net::PlayerHit relayed = h;
        relayed.player = static_cast<std::uint8_t>(peer);
        net_->broadcast(relayed, tick(), peer);
    } else if (peer != 0) {
        return;
    }
    const auto p = partners_.find(who);
    if (who == local_index_ || p == partners_.end() || p->second.map != local_map()) return;
    PcCombat_PartnerStruck(h.attack, h.point.data());
    SH_LOG_INFO(GAME, "[COOP] a monster's attack %d struck player %d (%s) at (%.2f, %.2f, %.2f)", h.attack, who,
                p->second.name.c_str(), h.point[0] / 4096.0, h.point[1] / 4096.0, h.point[2] / 4096.0);
}

int Session::partner_blow_hook() {
    Session& s = session();
    const int yaw = s.blow_yaw_;
    s.blow_yaw_ = -1;
    if (yaw < 0 || now_ms() - s.blow_ms_ > kBlowMs) return -1;
    SH_LOG_INFO(GAME, "[COOP] friendly fire: Harry flinches from a blow facing %d", yaw);
    return yaw;
}

// ---- pickups: a ghost of the item another player is taking --------------------------------------------------------

void Session::take_pickup(int peer, const net::Pickup& m) {
    const int who = hosting_ ? peer : m.player;
    if (hosting_ && (m.stage == net::PickupStage::Granted || m.stage == net::PickupStage::Refused)) return;
    if (!hosting_ && peer == 0 && (m.stage == net::PickupStage::Granted || m.stage == net::PickupStage::Refused)) {
        // The host's word on this player's own pickup.
        if (own_pickup_.flag != static_cast<int>(m.flag) || own_pickup_.clearance != 0) return;
        own_pickup_.clearance = m.stage == net::PickupStage::Granted ? 1 : -1;
        if (m.stage == net::PickupStage::Refused) {
            SH_LOG_INFO(GAME, "[COOP] player %d was first to %s: this player's pickup ends without it", m.player,
                        m.item.c_str());
        }
        return;
    }
    if (hosting_ && m.stage == net::PickupStage::Holds) {
        // Two players who reach for one item at the same moment both start their pickup before either hears of the
        // other: the first the host hears gets it, the other is refused (and his Holds goes no further).
        const int bit = static_cast<int>(m.flag);
        const auto c = pickup_claims_.find(bit);
        const bool taken = c == pickup_claims_.end() && bit < sh::ids::flag_bit_end() && gs::event_flag(bit);
        if ((c != pickup_claims_.end() && c->second.player != peer) || taken) {
            net::Pickup refused = m;
            refused.player = static_cast<std::uint8_t>(c != pickup_claims_.end() ? c->second.player : 0);
            refused.stage = net::PickupStage::Refused;
            net_->send(peer, refused, tick());
            SH_LOG_INFO(GAME, "[COOP] player %d reached for %s, which player %d %s: refused", peer, m.item.c_str(),
                        refused.player, taken ? "took" : "holds");
            return;
        }
        pickup_claims_[bit] = PickupClaim{peer, now_ms()};
        net::Pickup granted = m;
        granted.stage = net::PickupStage::Granted;
        net_->send(peer, granted, tick());
    } else if (hosting_) {
        if (const auto c = pickup_claims_.find(static_cast<int>(m.flag));
            c != pickup_claims_.end() && c->second.player == peer) {
            pickup_claims_.erase(c);
        }
    }
    if (hosting_) {
        net::Pickup relayed = m;
        relayed.player = static_cast<std::uint8_t>(peer);
        net_->broadcast(relayed, tick(), peer);
    } else if (peer != 0) {
        return;
    }
    if (who == local_index_) return;
    if (m.stage == net::PickupStage::Holds) {
        if (m.map != local_map()) return;
        ghosts_[static_cast<int>(m.flag)] = Ghost{who, now_ms()};
        SH_LOG_INFO(GAME, "[COOP] player %d is taking %s: its ghost shows here", who, m.item.c_str());
        return;
    }
    if (ghosts_.erase(static_cast<int>(m.flag)) != 0) {
        SH_LOG_INFO(GAME, "[COOP] player %d %s %s", who, m.stage == net::PickupStage::Took ? "took" : "left",
                    m.item.c_str());
    }
}

// This player's pickup question closed: the others hear whether he took the item.
void Session::pickup_frame() {
    if (hosting_) {
        // A claim whose Took or Left never came (a lost message) ends as a ghost does.
        for (auto c = pickup_claims_.begin(); c != pickup_claims_.end();) {
            c = now_ms() - c->second.since_ms > 60000 ? pickup_claims_.erase(c) : std::next(c);
        }
    }
    if (own_pickup_.flag < 0) return;
    if (gs::game_state() != gs::GameState::InGame || gs::sys_state() != gs::SysState::Gameplay) return;
    if (own_pickup_.clearance < 0) {
        own_pickup_ = {};  // refused: the player who was first tells the others what became of it
        return;
    }
    const bool took = gs::event_flag(own_pickup_.flag);
    net::Pickup m{static_cast<std::uint8_t>(local_index_), own_pickup_.item,
                  static_cast<std::uint32_t>(own_pickup_.flag), took ? net::PickupStage::Took : net::PickupStage::Left,
                  local_map().empty() ? std::string("-") : local_map(), 0, 0, 0};
    if (hosting_) {
        net_->broadcast(m, tick());
        if (const auto c = pickup_claims_.find(own_pickup_.flag); c != pickup_claims_.end() && c->second.player == 0) {
            pickup_claims_.erase(c);
        }
    } else {
        net_->send(0, m, tick());
    }
    own_pickup_ = {};
}

int Session::pickup_clearance_hook(int flag) {
    Session& s = session();
    if (!s.playing() || s.own_pickup_.flag != flag) return 1;
    if (s.own_pickup_.clearance == 0 && now_ms() - s.own_pickup_.asked_ms > 3000) {
        // A host that does not answer (an old message lost on a link made again) does not keep the player crouched.
        SH_LOG_INFO(GAME, "[COOP] no word from the host on %s: the pickup goes on", s.own_pickup_.item.c_str());
        s.own_pickup_.clearance = 1;
    }
    return s.own_pickup_.clearance;
}

float Session::pickup_ghost_hook(const char* flag) {
    Session& s = session();
    if (s.ghosts_.empty() || flag == nullptr) return -1.0f;
    const auto it = s.ghosts_.find(sh::ids::flag_number(flag));
    if (it == s.ghosts_.end()) return -1.0f;
    const std::uint64_t now = now_ms();
    constexpr std::uint64_t kLongestMs = 60000;  // a question nobody closes (a lost message) ends the ghost
    if (now - it->second.since_ms > kLongestMs) {
        s.ghosts_.erase(it);
        return -1.0f;
    }
    // Fades out over 700 ms and back in over 700 ms, never quite gone.
    return 0.9f * ghost_pulse(now - it->second.since_ms);
}

// ---- the story's gates ----------------------------------------------------------------------------------------------

bool Session::everyone_here(std::int32_t radius) const {
    if (!playing()) return true;
    const std::string map = local_map();
    std::vector<sh::coop::PlayerSpot> spots;
    const ent::Vec3 me = gs::chara_position(0);
    spots.push_back({me.x, me.z, !dead_, true});
    for (const auto& [i, p] : partners_) {
        sh::coop::PlayerSpot spot;
        spot.alive = p.alive;
        spot.on_map = p.map == map && p.body.known();
        if (spot.on_map) {
            spot.x = p.body.newest().x;
            spot.z = p.body.newest().z;
        }
        spots.push_back(spot);
    }
    return sh::coop::everyone_near(spots, me.x, me.z, radius);
}

bool Session::all_players_near(std::int32_t radius) const { return everyone_here(radius); }

int Session::partners_long_gun_ammo() const {
    if (!playing()) return 0;
    const std::string map = local_map();
    int n = 0;
    for (const auto& [i, p] : partners_) {
        if (!p.alive || p.map != map) continue;
        // His slots as he sent them, each gun with the rounds in it: the game's own test over them (no gun in hand).
        std::vector<sh::inventory::Slot> slots;
        for (const net::KitEntry& k : p.items) {
            const int id = sh::ids::item_number(k.item.c_str());
            if (id > 0 && id < 0xFF) slots.push_back({id, k.count, 0, 0});
        }
        const auto slot_at = [&slots](int k) -> sh::inventory::Slot {
            // The scan ends at the first slot of item 0.
            return k < static_cast<int>(slots.size()) ? slots[static_cast<std::size_t>(k)]
                                                      : sh::inventory::Slot{0, 0, 0, 0};
        };
        if (sh::inventory::has_usable_ammo(slot_at, -1, 0, sh::inventory::game::item_rules())) ++n;
    }
    if (n != long_gun_partners_) {
        long_gun_partners_ = n;
        SH_LOG_INFO(GAME, "[COOP] %d partner(s) on %s carry a gun with ammunition", n, map.c_str());
    }
    return n;
}

bool Session::gather(std::int32_t radius, const std::string& message) {
    if (everyone_here(radius)) return true;
    const std::uint64_t now = now_ms();
    if (now - wait_notice_ms_ > kNoticeEveryMs) {
        wait_notice_ms_ = now;
        const std::string key = message.empty() ? rules().wait_message : message;
        notice(key.c_str());
        SH_LOG_INFO(GAME, "[COOP] the story waits for every player within %.1f m", radius / 4096.0);
    }
    return false;
}

}  // namespace sh::features::coop
