// The game's NPC main loop on the engine (src/engine/entities/npc_director.h): the room's spawn
// pass from the map's spawn table, the per-tick update of every NPC slot (distance review, visibility, behaviour,
// draw), the radio's static and the enemy kill bookkeeping. The NPC slots are the session's character records;
// their record work (pose, draw, behaviour) goes through game_link.h.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "engine/app/pc_paths.h"
#include "engine/chara/chara_library.h"
#include "engine/effects/effects_file.h"
#include "engine/entities/character_record.h"
#include "engine/entities/game/radio_state.h"
#include "engine/entities/game/remains_host.h"
#include "engine/entities/npc_director.h"
#include "engine/game_state/game_state.h"
#include "engine/config/pc_config.h"
#include "engine/game_state/session.h"
#include "engine/gameflow/game/game_link.h"
#include "engine/gameflow/map_event_state.h"
#include "engine/ids/game_numbers.h"
#include "engine/log/sh_log.h"
#include "engine/loop/frame_view.h"
#include "engine/loop/game_random.h"
#include "engine/maps/map_runtime.h"
#include "engine/player/player.h"
#include "engine/screens/screens_view.h"

extern "C" {
void Collision_FlagsLocationUpdate(const void* chara);
void Collision_FlagsUpdate(void);
void Chara_KillCountUpdate(void* chara);
void Chara_DamagedFlagUpdate(void* chara);
void PcCombat_StandInBegin(int slot);
void PcCombat_StandInEnd(void);
}

namespace {

// The live monsters a map allows; smart_enemies (GAMEPLAY CHANGE) raises it to five where any are allowed.
std::int32_t live_enemy_cap() {
    const std::int32_t cap = sh::game::session().system.scene.npc_flags_owner;
    return sh::config::settings().smartEnemies != 0 && cap > 0 ? std::max<std::int32_t>(cap, 5) : cap;
}

namespace ent = sh::entities;
namespace link = sh::gameflow::game;
namespace gs = sh::game_state;
using sh::game::PlayerVar;

// While it lives, a multiplayer game's copy of a monster sees the partner it goes for in the player's place
// (sh::coop::Link::monster_target); the player's record is whole again after.
class StandIn {
public:
    explicit StandIn(int slot) { PcCombat_StandInBegin(slot + 1); }
    ~StandIn() { PcCombat_StandInEnd(); }
    StandIn(const StandIn&) = delete;
    StandIn& operator=(const StandIn&) = delete;
};

constexpr int kNoChara = 0;
constexpr int kPadlock = 44;
constexpr int kMonsterCybil = 24;
constexpr int kSlotCount = 120;
constexpr int kLegacySlots = 32;
constexpr int kNormalDifficulty = 0;
constexpr std::uint32_t kRadioOn = 1u << 0;
constexpr int kRadioLoop = 1280 + 0x29;
constexpr std::uint32_t kFlagDamaged = 1u << 5;
constexpr std::uint32_t kFlagDead = 1u << 6;

// The rules of gamedata/npc/rules.json; the compiled-in defaults carry the same numbers if the file is unreadable.
ent::NpcDirector& director() {
    static ent::NpcDirector* d = nullptr;
    if (d == nullptr) {
        char mods[1024];
        PcPaths_ExeFile(mods, sizeof(mods), "mods");
        std::string source;
        sh::Result<std::string> text = sh::effects::read_effect_file(link::gamedata_path(), mods, "npc/rules.json", &source);
        sh::Result<ent::NpcRules> rules =
            text ? ent::parse_npc_rules(text.value()) : sh::Result<ent::NpcRules>::fail(text.error());
        ent::NpcRules chosen;
        if (rules) {
            chosen = std::move(rules.value());
            SH_LOG("[NPC] rules from %s", source.c_str());
        } else {
            SH_ERR("[NPC] %s - built-in rules", rules.error().c_str());
        }
        d = new ent::NpcDirector(std::move(chosen), ent::NpcCharaIds{kNoChara, kPadlock, kMonsterCybil});
        const sh::chara::CharaNumbering& numbering = sh::chara::CharaLibrary::default_numbering();
        d->resolve([&](const std::string& id) { return numbering ? numbering(id) : -1; });
    }
    return *d;
}

std::uint32_t* bits_of(std::int32_t& word) { return reinterpret_cast<std::uint32_t*>(&word); }
bool bit(const std::uint32_t* bits, int idx) { return ((bits[idx >> 5] >> (idx & 0x1F)) & 1u) != 0; }

class GameNpcHost final : public ent::NpcHost {
public:
    void player_position(std::int32_t& x, std::int32_t& z) override {
        x = static_cast<std::int32_t>(sh::game::player().get(PlayerVar::PositionX));
        z = static_cast<std::int32_t>(sh::game::player().get(PlayerVar::PositionZ));
    }
    void camera_position(std::int32_t& x, std::int32_t& z) override { link::view_position_xz(x, z); }
    bool chunked_interior() override { return link::map_chunked_interior(); }
    bool long_view() override { return link::long_view_active(); }
    bool point_in_view(std::int32_t x, std::int32_t z) override { return link::world_point_in_view(x, z); }
    bool hide_distance_from_player() override {
        return (sh::game::session().system.environment.current.preset.flags & 0x2) != 0;
    }

    std::int32_t frame_vblanks() override { return link::vblanks(); }
    bool spawning_blocked() override { return sh::game::session().sys_flag(sh::game::sys_flag::kNoEnemySpawn); }
    bool row_enabled(int row) override { return link::saved_enemy_alive(row); }
    bool row_occupied(int row) override { return bit(bits_of(sh::game::session().system.scene.spawned_groups), row); }
    bool difficulty_allows(std::int32_t minimum) override { return gs::save_difficulty() >= minimum; }
    bool ground_allows(std::int32_t x, std::int32_t z) override { return link::spawn_position_ok(x, z); }
    std::uint32_t npc_slots_taken() override { return static_cast<std::uint32_t>(sh::game::session().system.scene.npc_flags); }
    std::int32_t npc_slot_limit() override { return live_enemy_cap(); }

    void spawn(const ent::SpawnRequest& request) override {
        const std::int32_t ground = link::collision_ground(request.data.x, request.data.z);
        link::npc_spawn_at(request.slot, request.chara, request.row, request.data.flags, request.data.x, ground,
                           request.data.z, static_cast<std::int16_t>(request.data.rotation_y * 16));
        if (static_cast<std::uint32_t>(request.slot) < static_cast<std::uint32_t>(kLegacySlots)) {
            sh::game::session().system.scene.npc_flags |= 1 << request.slot;
        }
        std::uint32_t* groups = bits_of(sh::game::session().system.scene.spawned_groups);
        groups[request.row >> 5] |= 1u << (request.row & 0x1F);
    }

    std::int32_t stereo_balance(std::int32_t x, std::int32_t z) override { return link::stereo_balance(x, z); }
    std::int32_t square_root_q12(std::int32_t v) override { return link::square_root_q12(v); }
    void radio_start(int channel) override { gs::sound_command(static_cast<std::uint16_t>(kRadioLoop + channel)); }
    void radio_update(int channel, std::int32_t balance, std::int32_t volume) override {
        link::sound_attributes(kRadioLoop + channel, static_cast<std::int8_t>(balance), static_cast<std::uint8_t>(volume));
    }
    void radio_stop(int channel) override { link::stop_sound(kRadioLoop + channel); }
    bool radio_static_allowed(int heard, int nearest_slot, std::uint32_t nearest_sq) override {
        return link::hook_radio_static(heard, nearest_slot, nearest_sq);
    }
};

// The radio channels' memory across ticks and rooms.
ent::RadioChannels& radio() {
    static ent::RadioChannels r;
    return r;
}

// The NPC slots of the session's character records, as the director's tick pass drives them.
class GameNpcSlots final : public ent::NpcSlots {
public:
    // Tick, draw and distance review cover every slot; radio and room rows only the room spawner's.
    int slot_count() override { return kSlotCount; }

    ent::NpcView view(int slot) override {
        const link::NpcRecordView r = link::npc_record_view(slot);
        ent::NpcView v;
        v.chara = r.chara;
        v.x = r.x;
        v.z = r.z;
        v.health = r.health;
        v.no_radio_static = r.no_radio_static;
        v.remains = ent::game::remains::is_statue(slot);
        return v;
    }
    void free(int slot) override {
        ent::game::remains::slot_freed(slot);
        kept_[static_cast<std::size_t>(slot)].frames = 0;
        link::npc_free(slot);
    }
    bool visible(int slot) override { return link::npc_visible(slot); }
    void set_visible(int slot, bool on) override { link::npc_set_visible(slot, on); }
    void unlock_animation(int slot) override { link::npc_unlock_animation(slot); }
    // Also latches the record's animation data for the rest of this slot's tick (the behaviour may change the id).
    bool animation_loaded(int slot) override {
        anim_ = link::chara_anim_data_index(link::npc_chara(slot));
        return static_cast<std::int8_t>(anim_) != -1;
    }
    bool has_behaviour(int slot) override { return link::npc_has_behaviour(slot); }
    void pose_still(int slot, const ent::NpcRules::IdleClip* idle, std::int32_t idle_duration) override {
        if (ent::game::remains::is_statue(slot)) {
            link::npc_pose_frozen(slot, anim_);
            return;
        }
        // Without a behaviour nothing writes the root's world transform: pose and place it here. Standing actors
        // breathe instead of freezing at keyframe 0.
        link::npc_pose_still(slot, anim_, idle != nullptr, idle != nullptr ? idle->first : 0,
                             idle != nullptr ? idle->last : 0, idle_duration);
    }
    void draw(int slot) override { link::npc_draw(slot, anim_); }
    std::int32_t control_state(int slot) override { return link::npc_control_state(slot); }
    void restart_state(int slot) override { link::npc_restart_state(slot); }
    void before_behaviour(int slot) override {
        const StandIn stand_in(slot);
        void* npc = link::npc_record(slot);
        link::attack_tick_reset(npc);
        Chara_DamagedFlagUpdate(npc);
        Collision_FlagsLocationUpdate(npc);
    }
    bool pose_ready(int slot) override {
        (void)slot;
        return link::anim_data_ready(anim_);
    }
    void behave(int slot) override {
        void* npc = link::npc_record(slot);
        if (link::pick_npc_tick(slot)) {
            // Console FREEZE: no AI tick, the bones keep last frame's pose.
        } else if (link::keyframe_viewer_on(slot)) {
            link::keyframe_viewer_pose(anim_);
        } else {
            const StandIn stand_in(slot);
            link::npc_behaviour_run(slot, anim_);
            Collision_FlagsUpdate();
            Chara_KillCountUpdate(npc);
            link::attack_settle(npc);
        }
    }

    // Asked once an update: a frame's end also numbers the kept poses and notes its step for their way between two.
    bool frame_ends() override {
        const sh::loop::FrameTiming& t = sh::loop::frame_timing();
        if (t.game_frame != 0) {
            ++frame_serial_;
            frame_first_delta_ = t.delta;
            frame_delta_ = t.game_frame_delta;
        }
        return t.game_frame != 0;
    }
    void frame_step(bool on) override {
        sh::loop::FrameTiming& t = sh::loop::frame_timing();
        if (on) {
            update_delta_ = t.delta;
            update_gravity_ = t.gravity;
            // A step the game set itself this update (a stopped clock) stays as it is.
            if (t.delta == t.game_frame_update_delta) {
                t.delta = t.game_frame_delta;
                t.gravity = t.game_frame_gravity;
            }
        } else {
            t.delta = update_delta_;
            t.gravity = update_gravity_;
        }
    }
    void keep_pose(int slot) override {
        KeptPose& k = kept_[static_cast<std::size_t>(slot)];
        int count = 0;
        const auto* bones = static_cast<const ent::BoneCoord*>(link::anim_bone_coords(anim_, count));
        const int chara = link::npc_chara(slot);
        if (bones == nullptr) {
            k.frames = 0;
            return;
        }
        // A new character, another skeleton or a frame missed: nothing to move on from.
        const bool continues = k.frames > 0 && k.serial + 1 == frame_serial_ && k.chara == chara && k.anim == anim_ &&
                               static_cast<int>(k.newest.size()) == count;
        k.older.swap(k.newest);
        k.newest.resize(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            k.newest[static_cast<std::size_t>(i)] = {bones[i].local, bones[i].world, bones[i].world_current};
        }
        if (!continues) {
            k.older = k.newest;
        }
        k.chara = chara;
        k.anim = anim_;
        k.serial = frame_serial_;
        k.frames = continues ? 2 : 1;
    }
    bool show_kept_pose(int slot) override {
        KeptPose& k = kept_[static_cast<std::size_t>(slot)];
        int count = 0;
        auto* bones = static_cast<ent::BoneCoord*>(link::anim_bone_coords(anim_, count));
        if (k.frames == 0 || k.serial != frame_serial_ || bones == nullptr || k.anim != anim_ ||
            static_cast<int>(k.newest.size()) != count) {
            return false;
        }
        // An update behind the game: the frame's own update shows the first part of the way from the frame before, the
        // last update before the next frame the newest pose (at fps_cap 30 every update is a frame and shows it).
        const sh::loop::FrameTiming& t = sh::loop::frame_timing();
        const std::int32_t passed = frame_first_delta_ + (t.game_frame != 0 ? 0 : t.game_frame_open_delta);
        const std::int32_t way = frame_delta_ > 0 ? std::min<std::int32_t>(4096, (passed << 12) / frame_delta_) : 4096;
        k.blended = way < 4096 && k.frames > 1 && blendable(k);
        for (int i = 0; i < count; ++i) {
            const PoseBone& to = k.newest[static_cast<std::size_t>(i)];
            ent::BoneCoord& b = bones[i];
            if (!k.blended) {
                b.local = to.local;
                b.world = to.world;
                b.world_current = to.world_current;
                continue;
            }
            const PoseBone& from = k.older[static_cast<std::size_t>(i)];
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    b.local.m[r][c] = static_cast<std::int16_t>(
                        from.local.m[r][c] + (((to.local.m[r][c] - from.local.m[r][c]) * way) >> 12));
                }
                b.local.t[r] =
                    from.local.t[r] +
                    static_cast<std::int32_t>((static_cast<std::int64_t>(to.local.t[r] - from.local.t[r]) * way) >> 12);
            }
            b.world_current = 0;
        }
        return true;
    }
    void pose_drawn(int slot) override {
        KeptPose& k = kept_[static_cast<std::size_t>(slot)];
        if (!k.blended) {
            return;
        }
        k.blended = false;
        int count = 0;
        auto* bones = static_cast<ent::BoneCoord*>(link::anim_bone_coords(anim_, count));
        for (int i = 0; i < count && bones != nullptr; ++i) {
            const PoseBone& to = k.newest[static_cast<std::size_t>(i)];
            bones[i].local = to.local;
            bones[i].world = to.world;
            bones[i].world_current = to.world_current;
        }
    }

private:
    struct PoseBone {
        sh::camera::Matrix local;
        sh::camera::Matrix world;
        std::uint32_t world_current;
    };
    // A monster's pose after its last two frames.
    struct KeptPose {
        std::vector<PoseBone> older;
        std::vector<PoseBone> newest;
        int chara = 0;
        int anim = -1;
        std::uint32_t serial = 0;
        int frames = 0;  // 0 none kept, 1 only the newest, 2 both
        bool blended = false;
    };

    // Two frames that lie further apart than a step of motion (a teleport, a snapped turn) are shown as the newest.
    static bool blendable(const KeptPose& k) {
        constexpr std::int32_t kMaxMove = 128;  // half a metre of the root, 256 units a metre
        constexpr int kMaxTurn = 2048;          // a rotation entry, Q12: about 30 degrees
        for (std::size_t i = 0; i < k.newest.size(); ++i) {
            const sh::camera::Matrix& a = k.older[i].local;
            const sh::camera::Matrix& b = k.newest[i].local;
            for (int r = 0; r < 3; ++r) {
                if (i == 0 && std::abs(b.t[r] - a.t[r]) > kMaxMove) {
                    return false;
                }
                for (int c = 0; c < 3; ++c) {
                    if (std::abs(b.m[r][c] - a.m[r][c]) > kMaxTurn) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    // The kept poses outlive the update's slots object: they carry from one console frame to the updates after it.
    struct Poses {
        std::array<KeptPose, kSlotCount> kept;
        std::uint32_t frame_serial = 0;
        std::int32_t frame_first_delta = 0;
        std::int32_t frame_delta = 0;
    };
    static Poses& poses() {
        static Poses p;
        return p;
    }

    int anim_ = 0;
    std::array<KeptPose, kSlotCount>& kept_ = poses().kept;
    std::uint32_t& frame_serial_ = poses().frame_serial;
    std::int32_t& frame_first_delta_ = poses().frame_first_delta;
    std::int32_t& frame_delta_ = poses().frame_delta;
    std::int32_t update_delta_ = 0;
    std::int32_t update_gravity_ = 0;
};

}  // namespace

sh::entities::game::RadioState sh::entities::game::radio_state() {
    RadioState out;
    out.on = (link::item_toggle_flags() & kRadioOn) != 0;
    const auto& channels = radio().channels();
    for (std::size_t i = 0; i < out.channels.size(); ++i) {
        out.channels[i].sound = kRadioLoop + static_cast<int>(i);
        out.channels[i].playing = channels[i].playing;
        out.channels[i].target = channels[i].target;
    }
    for (std::size_t i = 0; i < out.heard.size(); ++i) {
        const ent::RadioEntry& e = director().radio().entry(static_cast<int>(i));
        out.heard[i].slot = e.slot;
        out.heard[i].distance_sq = e.distance_sq;
    }
    return out;
}

extern "C" {

void Savegame_EnemyStateUpdate(void* chara) {
    // Console and pool spawns reuse the group field as their slot index; they carry no save identity.
    const int slot = link::npc_slot_of(chara);
    if (slot >= 0 && slot < kSlotCount && link::npc_debug_spawned(slot)) {
        return;
    }
    if (ent::saved_kill_persists(director().rules(), gs::save_difficulty() > kNormalDifficulty,
                                 [] { return sh::loop::game_random().next_q12_fraction(); })) {
        link::forget_saved_enemy(link::chara_record_group(chara));
    }
}

void Chara_DamagedFlagUpdate(void* chara) {
    const std::uint32_t flags = link::chara_record_flags(chara);
    link::set_chara_record_flags(chara, ent::damage_pending(link::chara_record_damage(chara)) ? (flags | kFlagDamaged)
                                                                                            : (flags & ~kFlagDamaged));
}

void Chara_KillCountUpdate(void* chara) {
    // The record keeps its flag mask in the heading word.
    if (ent::kill_credit_due(link::chara_record_health(chara), link::chara_record_heading_word(chara))) {
        const int counter = ent::kill_tally_counter(
            director().rules(), link::chara_record_attack_received(chara),
            [](std::int32_t attack) { return link::attack_kill_class(attack); },
            [](std::int32_t attack) { return sh::ids::mod_attack_weapon(attack) >= 0; });
        if (counter >= 0) {
            sh::screens::add_enemy_kill(counter != 0);
        }
        link::set_chara_record_flags(chara, link::chara_record_flags(chara) | kFlagDead);
    }
}

namespace {

void spawn_rows(GameNpcHost& host, bool inner_ring) {
    // The two groups of sixteen rows are one run of 32.
    std::array<ent::SpawnRow, ent::NpcDirector::kRowCount> rows;
    for (int i = 0; i < ent::NpcDirector::kRowCount; i++) {
        const sh::maps::SpawnPoint& info = sh::maps::map_runtime().spawn(i);
        ent::SpawnRow& row = rows[i];
        row.flags = info.flags;
        row.chara = info.chara;
        row.x = info.x;
        row.z = info.z;
        row.rotation_y = info.rotation_y;
        row.difficulty_min = info.difficulty_min;
    }
    director().spawn_pass(host, inner_ring, rows, sh::maps::map_runtime().group_chara(0),
                          sh::maps::map_runtime().group_chara(1));
}

}  // namespace

void Game_NpcRoomInitSpawn(unsigned int cond) {
    GameNpcHost host;
    if (cond == false) {
        radio().forget(host);
        link::overlay_npc_spawn_event();
    }
    spawn_rows(host, cond != 0);
    if (cond == false) {
        ent::game::remains::room_entered();
    }
}

void Game_NpcRoomSpawnAround() {
    GameNpcHost host;
    spawn_rows(host, false);
}

void Game_NpcUpdate(void) {
    GameNpcHost host;
    GameNpcSlots slots;
    link::demo_random_backup();
    link::demo_random_restore();
    sh::gameflow::map_event_state().radio_pitch =
        director().update(host, slots, radio(), (link::item_toggle_flags() & kRadioOn) != 0);
    ent::game::remains::tick([](int chara) { return director().is_actor(chara) && director().is_monster(chara); });
}

void Radio_NpcInfoClear(void) {
    GameNpcHost host;
    radio().forget(host);
}

void Game_RadioSoundStop(void) {
    GameNpcHost host;
    radio().silence(host);
}

unsigned int Math_Distance2dCheck(const std::int32_t* from, const std::int32_t* to, std::int32_t radius) {
    return ent::outside_radius(from[0], from[2], to[0], to[2], radius);
}

}  // extern "C"
