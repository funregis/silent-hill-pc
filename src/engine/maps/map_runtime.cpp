#include "engine/maps/map_runtime.h"

#include <algorithm>

#include "engine/log/sh_log.h"
#include "engine/maps/weather_control.h"
#include "formats/common/json.h"

namespace sh::maps {

namespace cam = sh::camera;

namespace {

bool metres(const sh::json::Value& obj, const char* key, std::int32_t* out) {
    const sh::json::Value* v = obj.find(key);
    if (v == nullptr || !v->is_number()) {
        return false;
    }
    // Q12 like the game's constants: the float product, truncated.
    *out = static_cast<std::int32_t>(static_cast<float>(v->number()) * 4096.0f);
    return true;
}

}  // namespace

// Outlives the object, which begin() starts anew.
static std::uint32_t next_added_solids_generation() {
    static std::uint32_t loads = 0;
    return ++loads;
}

void MapRuntime::tool_set_added_solids(std::vector<sh::convert::mapdata::AddedSolid> solids) {
    added_solids_ = std::move(solids);
    added_solids_generation_ = next_added_solids_generation();
}

bool MapRuntime::load_rooms(std::string_view relative_view, std::string_view text, MapRoomsHost& host) {
    rooms_loaded_ = false;
    rooms_ = Rooms{};
    rooms_host_ = nullptr;
    const std::string relative(relative_view);
    auto doc = sh::json::parse(text);
    if (!doc) {
        SH_ERR("[ROOMS] %s: %s", relative.c_str(), doc.error().c_str());
        return false;
    }
    Rooms r;
    if (const sh::json::Value* zones = doc.value().find("zones")) {
        const sh::json::Value* rule = zones->find("rule");
        if (rule == nullptr || !rule->is_string() || rule->string().empty()) {
            SH_ERR("[ROOMS] %s: \"zones\" needs a \"rule\" (a Lua function of the map's hooks)", relative.c_str());
            return false;
        }
        r.rule = rule->string();
        if (const sh::json::Value* table = zones->find("table")) {
            if (!table->is_string()) {
                SH_ERR("[ROOMS] %s: \"zones.table\" is a table name", relative.c_str());
                return false;
            }
            r.zone_table = true;
            r.zone_cells = host.table(name_, table->string());
        }
    }
    if (const sh::json::Value* grid = doc.value().find("grid")) {
        RoomGrid g;
        if (!metres(*grid, "min_x", &g.min_x) || !metres(*grid, "max_x", &g.max_x) ||
            !metres(*grid, "min_z", &g.min_z) || !metres(*grid, "max_z", &g.max_z)) {
            SH_ERR("[ROOMS] %s: \"grid\" needs min_x, max_x, min_z, max_z in metres", relative.c_str());
            return false;
        }
        if (const sh::json::Value* empty = grid->find("empty_room")) {
            if (!empty->is_integer() || empty->integer() < 0 || empty->integer() > 255) {
                SH_ERR("[ROOMS] %s: \"grid.empty_room\" is a room 0..255", relative.c_str());
                return false;
            }
            g.empty_cell_room = static_cast<std::uint8_t>(empty->integer());
        }
        g.cells = host.table(name_, "rooms");
        r.grid = g;
        r.has_grid = true;
    }
    if (const sh::json::Value* areas = doc.value().find("areas")) {
        if (!areas->is_array()) {
            SH_ERR("[ROOMS] %s: \"areas\" is a list of rectangles", relative.c_str());
            return false;
        }
        for (const sh::json::Value& a : areas->array()) {
            Rooms::Area area{};
            const sh::json::Value* room = a.find("room");
            if (!metres(a, "min_x", &area.min_x) || !metres(a, "max_x", &area.max_x) ||
                !metres(a, "min_z", &area.min_z) || !metres(a, "max_z", &area.max_z) || room == nullptr ||
                !room->is_integer() || room->integer() < 1 || room->integer() > 255) {
                SH_ERR("[ROOMS] %s: an area needs min_x, max_x, min_z, max_z in metres and a room 1..255",
                       relative.c_str());
                return false;
            }
            area.room = static_cast<std::uint8_t>(room->integer());
            r.areas.push_back(area);
        }
    }
    rooms_ = std::move(r);
    rooms_host_ = &host;
    rooms_loaded_ = true;
    return true;
}

std::uint8_t MapRuntime::room_at(std::int32_t x, std::int32_t z) const {
    if (!rooms_loaded_) {
        return 0;
    }
    for (const Rooms::Area& a : rooms_.areas) {
        if (x >= a.min_x && x < a.max_x && z >= a.min_z && z < a.max_z) {
            return a.room;
        }
    }
    std::uint8_t room = 0;
    long long r = 0;
    if (!rooms_.rule.empty() && rooms_host_ != nullptr && rooms_host_->call_rule(rooms_.rule, x, z, &r)) {
        if (!rooms_.zone_table) {
            room = static_cast<std::uint8_t>(r);
        } else if (r >= 0 && static_cast<unsigned long long>(r) < rooms_.zone_cells.size()) {
            room = rooms_.zone_cells[static_cast<std::size_t>(r)];
        }
    }
    if (room == 0 && rooms_.has_grid) {
        room = room_grid_lookup(rooms_.grid, x, z);
    }
    return room;
}

MapRuntime::MapRuntime() : weather_control_(std::make_unique<WeatherControl>()) {}
MapRuntime::~MapRuntime() = default;
MapRuntime::MapRuntime(MapRuntime&&) noexcept = default;
MapRuntime& MapRuntime::operator=(MapRuntime&&) noexcept = default;

bool MapRuntime::snowing() const {
    return weather_control_->words().snow_flag != 0;
}

bool MapRuntime::raining() const {
    return weather_control_->words().rain_flag != 0;
}

int MapRuntime::map_type_of(std::string_view name) {
    for (std::size_t i = 0; i < kMapTypeNames.size(); ++i) {
        if (kMapTypeNames[i] == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void MapRuntime::begin(std::string_view map) {
    // Once a map was in place the game always has one (its records were rebuilt in place on every load).
    const bool loaded = loaded_;
    *this = MapRuntime{};
    name_ = std::string(map);
    loaded_ = loaded;
}

int MapRuntime::map_effect_of(std::string_view name) {
    for (std::size_t i = 0; i < kMapEffectNames.size(); ++i) {
        if (kMapEffectNames[i] == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void MapRuntime::set_event_handler(int index, bool present) {
    if (index >= 0 && index < kEventHandlers) {
        handlers_[static_cast<std::size_t>(index)] = present;
    }
}

bool MapRuntime::event_handler(int index) const {
    if (index < 0 || index >= kEventHandlers) {
        return false;
    }
    return handlers_[static_cast<std::size_t>(index)];
}

void MapRuntime::run_event_handler(int index) {
    if (!event_handler(index)) {
        return;
    }
    // The script dispatcher calls the slot's events.lua function first; reaching here, the function is missing
    // (a broken or trimmed script): the slot does nothing, like an empty handler.
    static bool warned = false;
    if (!warned) {
        warned = true;
        SH_WARN("[MAP] %s: a map event handled by script is missing; the slot does nothing", name_.c_str());
    }
}

void MapRuntime::set_map_messages(const char** table) {
    messages_ = table;
    message_layer_ = MessageLayer::Map;
}

void MapRuntime::install_messages(MessageLayer layer, const char** table) {
    messages_ = table;
    message_layer_ = layer;
}

void MapRuntime::remember_messages() {
    remembered_messages_ = messages_;
    remembered_layer_ = message_layer_;
}

void MapRuntime::restore_messages() {
    if (remembered_messages_ != nullptr) {
        messages_ = remembered_messages_;
        message_layer_ = remembered_layer_;
    }
}

CharaUpdate MapRuntime::chara_update(int chara) const {
    const auto it = chara_updates_.find(chara);
    return it != chara_updates_.end() ? it->second : CharaUpdate::None;
}

void MapRuntime::set_chara_update(int chara, CharaUpdate update) {
    if (chara >= 0) {
        chara_updates_[chara] = update;
    }
}

int MapRuntime::chara_update_as(int chara) const {
    const auto it = chara_updates_as_.find(chara);
    return it != chara_updates_as_.end() ? it->second : -1;
}

void MapRuntime::set_chara_update_as(int chara, int as) {
    if (chara >= 0) {
        chara_updates_as_[chara] = as;
    }
}

bool MapRuntime::chara_effects(int chara) const { return chara_effects_.count(chara) != 0; }

void MapRuntime::set_chara_effects(int chara, bool on) {
    if (chara < 0) {
        return;
    }
    if (on) {
        chara_effects_.insert(chara);
    } else {
        chara_effects_.erase(chara);
    }
}

std::int16_t* MapRuntime::blood_splats() {
    // Outside the object: begin() starts everything else anew, the splats live through map changes.
    static std::array<std::int16_t, kBloodSplats> table{};
    return table.data();
}

MapPointRecord map_point_of(const ShMapPoint& d) {
    MapPointRecord p;
    p.x = d.positionX;
    p.z = d.positionZ;
    // The record's bit widths: paper map 5, weather on enter 4, loading screen 3, unused 4, two parameters of 8.
    p.packed = (static_cast<std::uint32_t>(d.paperMapIdx) & 0x1Fu) |
               ((static_cast<std::uint32_t>(d.weatherOnEnter) & 0xFu) << 5) |
               ((static_cast<std::uint32_t>(d.loadingScreenId) & 0x7u) << 9) |
               ((static_cast<std::uint32_t>(d.unused4_12) & 0xFu) << 12) |
               (static_cast<std::uint32_t>(d.triggerParam0) << 16) | (static_cast<std::uint32_t>(d.triggerParam1) << 24);
    return p;
}

MapEventRecord map_event_of(const ShMapEvent& d) {
    MapEventRecord e;
    e.required_flag = d.requiredFlag;
    e.done_flag = d.completeFlag;
    e.trigger = static_cast<std::uint8_t>((static_cast<std::uint8_t>(d.triggerType) & 0xFu) |
                                          ((static_cast<std::uint8_t>(d.activationType) & 0xFu) << 4));
    e.point = d.mapPointIdx;
    e.required_item = d.requiredItemId;
    e.pad = d.pad7;
    e.action = (static_cast<std::uint32_t>(d.sysState) & 0x1Fu) | (static_cast<std::uint32_t>(d.eventParam) << 5) |
               ((static_cast<std::uint32_t>(d.transitionFlags) & 0x3Fu) << 13) |
               ((static_cast<std::uint32_t>(d.sfxPairIdx) & 0x1Fu) << 19) |
               ((static_cast<std::uint32_t>(d.setCameraRail) & 0x1u) << 24) |
               ((static_cast<std::uint32_t>(d.mapIdx) & 0x3Fu) << 25) | ((static_cast<std::uint32_t>(d.bit31) & 0x1u) << 31);
    return e;
}

CollisionTriggerRecord collision_trigger_of(const ShMapCollision& d) {
    CollisionTriggerRecord t;
    t.packed = (static_cast<std::uint32_t>(d.isEndOfArray) & 0x1u) |
               ((static_cast<std::uint32_t>(static_cast<std::uint16_t>(d.positionX)) & 0x3FFu) << 1) |
               ((static_cast<std::uint32_t>(static_cast<std::uint16_t>(d.positionZ)) & 0x3FFu) << 11) |
               ((static_cast<std::uint32_t>(d.sizeX) & 0xFu) << 21) | ((static_cast<std::uint32_t>(d.sizeZ) & 0xFu) << 25) |
               ((static_cast<std::uint32_t>(d.height) & 0x7u) << 29);
    return t;
}

void MapRuntime::set_spawn(int row, const ShMapSpawn& disc) {
    SpawnPoint& p = spawn(row);
    p.x = disc.positionX;
    p.z = disc.positionZ;
    p.chara = disc.charaId;
    p.rotation_y = disc.rotationY;
    p.flags = disc.flags;
    // A 4-bit signed field on the disc.
    p.difficulty_min = static_cast<std::int8_t>(static_cast<std::int8_t>(disc.gameDifficultyMin << 4) >> 4);
}

void MapRuntime::load_data(const sh::convert::mapdata::MapData& data, const Kinds& kinds) {
    if (kinds.header) {
        music_track_ = data.header.bgmIdx;
        ambient_bank_ = data.header.ambientAudioIdx;
        light_mode_ = data.header.field16;
        weather_ = data.header.field17;
    }
    if (kinds.spawns) {
        for (int g = 0; g < kSpawnGroups; ++g) {
            for (int s = 0; s < kSpawnSlots; ++s) {
                set_spawn(g * kSpawnSlots + s, data.spawns.slots[g][s]);
            }
        }
        for (int i = 0; i < kGroupCharas; ++i) {
            group_charas_[static_cast<std::size_t>(i)] = data.spawns.charaGroupIds[i];
        }
    }
    if (kinds.points) {
        for (std::size_t i = 0; i < data.points.size() && i < points_.size(); ++i) {
            points_[i] = map_point_of(data.points[i]);
        }
    }
    if (kinds.events) {
        for (std::size_t i = 0; i < data.events.size() && i < events_.size(); ++i) {
            events_[i] = map_event_of(data.events[i]);
        }
        if (!data.mod_events.empty()) {
            add_mod_events(data, kinds.points ? static_cast<int>(data.points.size()) : -1,
                           static_cast<int>(data.events.size()));
        }
    }
    if (kinds.cameras) {
        camera_zones_ = camera_zones_of(data.cameras.data(), data.cameras.size());
        for (const sh::convert::mapdata::ModCamera& c : data.mod_cameras) {
            if (const Result<void> added = add_mod_camera(c, false); !added) {
                SH_ERR("[MAPDATA] %s: mod camera %s: %s", name_.c_str(), c.id.c_str(), added.error().c_str());
            }
        }
    }
    blood_pools_ = data.blood_pools;
    hidden_pieces_.clear();
    for (const sh::convert::mapdata::HiddenPiece& piece : data.hidden_pieces) hidden_pieces_.push_back(piece.piece);
    added_solids_ = data.added_solids;
    added_solids_generation_ = next_added_solids_generation();
    if (kinds.collision) {
        for (std::size_t i = 0; i < data.collision.size() && i < collision_.size(); ++i) {
            collision_[i] = collision_trigger_of(data.collision[i]);
        }
    }
}

void MapRuntime::add_mod_events(const sh::convert::mapdata::MapData& data, int point_count, int event_count) {
    // The list ends at the first event of trigger type -1; the mods' events take its place and the end follows them.
    int end = 0;
    while (end < event_count && end < kMapEvents && events_[static_cast<std::size_t>(end)].trigger_type() != -1) {
        ++end;
    }
    MapEventRecord end_mark = end < event_count ? events_[static_cast<std::size_t>(end)] : MapEventRecord{};
    end_mark.trigger = static_cast<std::uint8_t>((end_mark.trigger & 0xF0u) | 0x0Fu);
    int next_point = point_count;
    int next_slot = kEventScriptSlots - 1;
    for (const sh::convert::mapdata::ModEvent& e : data.mod_events) {
        if (end + 1 >= kMapEvents) {
            SH_ERR("[MAPDATA] %s: mod event %s: the event list is full (%d)", name_.c_str(), e.id.c_str(), kMapEvents);
            break;
        }
        ShMapEvent record = e.record;
        if (e.own_point) {
            if (next_point < 0 || next_point >= kMapPoints) {
                SH_ERR("[MAPDATA] %s: mod event %s: no room for a point of its own (the map's points %s)",
                       name_.c_str(), e.id.c_str(), next_point < 0 ? "are not loaded" : "are full");
                continue;
            }
            points_[static_cast<std::size_t>(next_point)] = map_point_of(e.point);
            record.mapPointIdx = static_cast<std::uint8_t>(next_point++);
        } else {
            record.mapPointIdx = e.point_index;
        }
        // Slots from the top down: the map's own handlers and the slots mods add to handlers.json count up from 0.
        while (next_slot >= 0 && handlers_[static_cast<std::size_t>(next_slot)]) {
            --next_slot;
        }
        if (next_slot < 0) {
            SH_ERR("[MAPDATA] %s: mod event %s: every handler slot below %d is taken", name_.c_str(), e.id.c_str(),
                   kEventScriptSlots);
            break;
        }
        record.eventParam = static_cast<std::uint8_t>(next_slot);
        if (!e.handler.empty()) {
            handlers_[static_cast<std::size_t>(next_slot)] = true;
        }
        events_[static_cast<std::size_t>(end)] = map_event_of(record);
        mod_events_.push_back({e.id, e.handler, end, next_slot});
        ++end;
        --next_slot;
    }
    events_[static_cast<std::size_t>(end)] = end_mark;
}

namespace {

StoryProbe& story_probe() {
    static StoryProbe probe;
    return probe;
}

// The zone a mod's entry gives: its record, or over the map's zone it replaces the keys it names.
cam::CameraRoad mod_camera_road(const sh::convert::mapdata::ModCamera& c, const cam::CameraRoad* replaced) {
    using Mod = sh::convert::mapdata::ModCamera;
    const cam::CameraRoad own = camera_zone_of(c.record);
    cam::CameraRoad road = replaced != nullptr ? *replaced : own;
    const auto given = [&](std::uint32_t key) { return (c.given & key) != 0; };
    if (given(Mod::kSwitchArea)) road.switch_area = own.switch_area;
    if (given(Mod::kRoadArea)) road.road_area = own.road_area;
    if (given(Mod::kFlags)) road.flags = own.flags;
    if (given(Mod::kAreaSize)) road.area_size = own.area_size;
    if (given(Mod::kRoadType)) road.road_type = own.road_type;
    if (given(Mod::kMoveY)) road.move_y_type = own.move_y_type;
    if (given(Mod::kCameraMove)) road.camera_move = own.camera_move;
    if (given(Mod::kRoadMaxY)) road.road_max_y = own.road_max_y;
    if (given(Mod::kRoadMinY)) road.road_min_y = own.road_min_y;
    if (given(Mod::kWatchOffsetY)) road.watch_offset_y = own.watch_offset_y;
    if (given(Mod::kLensFlare)) road.lens_flare = own.lens_flare;
    if (given(Mod::kFixAngleX)) road.fix_angle_x = own.fix_angle_x;
    if (given(Mod::kFixAngleY)) road.fix_angle_y = own.fix_angle_y;
    if (c.kind == Mod::Kind::Fixed) {
        // The shot does not travel: the follow camera's kinds of move have nothing to steer.
        road.camera_move = cam::CameraMove::Chase;
        road.road_area = road.switch_area;
        road.fixed.enabled = true;
        road.fixed.position = {c.position[0], c.position[1], c.position[2]};
        road.fixed.has_look_at = c.has_look_at;
        road.fixed.look_at = {c.look_at[0], c.look_at[1], c.look_at[2]};
        road.fixed.follow = c.follow;
        road.fixed.projection = static_cast<std::int16_t>(c.projection);
    }
    return road;
}

// A zone that engages nowhere: the selection skips one that asks for an enemy near and for none at once.
void switch_off(cam::CameraRoad& road) {
    road.flags |= cam::road_flags::use_without_enemy | cam::road_flags::use_with_enemy;
}

}  // namespace

void MapRuntime::set_story_probe(const StoryProbe& probe) { story_probe() = probe; }

bool MapRuntime::condition_holds(const sh::convert::mapdata::StoryCondition& when) {
    const StoryProbe& probe = story_probe();
    const auto flag = [&](const std::string& name) {
        return probe.flag_set != nullptr && probe.flag_set(name.c_str());
    };
    if (!when.any_story) {
        const char* story = probe.story != nullptr ? probe.story() : "";
        if (when.story != (story != nullptr ? story : "")) {
            return false;
        }
    }
    for (const std::string& name : when.required_flags) {
        if (!flag(name)) {
            return false;
        }
    }
    for (const std::string& name : when.forbidden_flags) {
        if (flag(name)) {
            return false;
        }
    }
    return true;
}

MapRuntime::StoryView MapRuntime::condition_view(const sh::convert::mapdata::StoryCondition& when,
                                                 std::string_view view_story) {
    if (!when.any_story && when.story != view_story) {
        return StoryView::OtherStory;
    }
    sh::convert::mapdata::StoryCondition flags = when;
    flags.any_story = true;
    return condition_holds(flags) ? StoryView::On : StoryView::Off;
}

bool MapRuntime::mod_camera_on(const ModCameraInfo& camera) const {
    return !camera.removed && camera.enabled && condition_holds(camera.when);
}

void MapRuntime::camera_zones_in_force(std::vector<cam::CameraRoad>& out) const {
    out = camera_zones_;
    if (mod_cameras_.empty()) {
        return;
    }
    using Kind = sh::convert::mapdata::ModCamera::Kind;
    out.resize(camera_zones_.size() + mod_cameras_.size());
    for (const ModCameraInfo& c : mod_cameras_) {
        const bool on = mod_camera_on(c);
        cam::CameraRoad& own = out[static_cast<std::size_t>(c.index)];
        if (c.replaces < 0) {
            own = c.road;
            if (!on) {
                switch_off(own);
            }
            continue;
        }
        // Its own place stays empty; the map's zone is its while it is on (the last one that is on wins).
        switch_off(own);
        if (on) {
            cam::CameraRoad& replaced = out[static_cast<std::size_t>(c.replaces)];
            if (c.kind == Kind::Off) {
                replaced = camera_zones_[static_cast<std::size_t>(c.replaces)];
                switch_off(replaced);
            } else {
                replaced = c.road;
            }
        }
    }
}

const ModCameraInfo* MapRuntime::mod_camera_at(int index) const {
    const ModCameraInfo* found = nullptr;
    for (const ModCameraInfo& c : mod_cameras_) {
        if (c.replaces < 0 ? c.index == index : (c.replaces == index && mod_camera_on(c))) {
            found = &c;
        }
    }
    return found;
}

Result<void> MapRuntime::add_mod_camera(const sh::convert::mapdata::ModCamera& camera, bool from_script) {
    if (camera.replaces >= static_cast<int>(camera_zones_.size())) {
        return Result<void>::fail("\"replaces\": " + std::to_string(camera.replaces) + ", the map has " +
                                  std::to_string(camera_zones_.size()) + " camera zones");
    }
    ModCameraInfo info;
    info.id = camera.id;
    info.kind = camera.kind;
    info.replaces = camera.replaces;
    info.enabled = camera.enabled;
    info.from_script = from_script;
    info.when = camera.when;
    info.road = mod_camera_road(
        camera, camera.replaces >= 0 ? &camera_zones_[static_cast<std::size_t>(camera.replaces)] : nullptr);
    for (ModCameraInfo& old : mod_cameras_) {
        if (old.id == camera.id) {
            if (!old.from_script) {
                return Result<void>::fail("a camera zone of the map's data has this id");
            }
            info.index = old.index;
            old = std::move(info);
            return Result<void>::ok();
        }
    }
    info.index = static_cast<int>(camera_zones_.size() + mod_cameras_.size());
    mod_cameras_.push_back(std::move(info));
    return Result<void>::ok();
}

bool MapRuntime::enable_mod_camera(std::string_view id, bool on) {
    for (ModCameraInfo& c : mod_cameras_) {
        if (c.id == id && !c.removed) {
            c.enabled = on;
            return true;
        }
    }
    return false;
}

bool MapRuntime::remove_mod_camera(std::string_view id) {
    for (ModCameraInfo& c : mod_cameras_) {
        if (c.id == id && !c.removed) {
            if (c.from_script) {
                c.removed = true;
            } else {
                c.enabled = false;
            }
            return true;
        }
    }
    return false;
}

void MapRuntime::tool_set_mod_cameras(std::string_view own,
                                      const std::vector<sh::convert::mapdata::ModCamera>& cameras) {
    for (ModCameraInfo& c : mod_cameras_) {
        if (c.id.starts_with(own)) {
            c.removed = true;
        }
    }
    for (const sh::convert::mapdata::ModCamera& camera : cameras) {
        if (camera.replaces >= static_cast<int>(camera_zones_.size())) {
            continue;
        }
        ModCameraInfo info;
        info.id = camera.id;
        info.kind = camera.kind;
        info.replaces = camera.replaces;
        info.enabled = camera.enabled;
        info.when = camera.when;
        info.road = mod_camera_road(
            camera, camera.replaces >= 0 ? &camera_zones_[static_cast<std::size_t>(camera.replaces)] : nullptr);
        const auto old = std::find_if(mod_cameras_.begin(), mod_cameras_.end(),
                                      [&camera](const ModCameraInfo& c) { return c.id == camera.id; });
        if (old != mod_cameras_.end()) {
            info.index = old->index;
            *old = std::move(info);
        } else {
            info.index = static_cast<int>(camera_zones_.size() + mod_cameras_.size());
            mod_cameras_.push_back(std::move(info));
        }
    }
}

const ModEventInfo* MapRuntime::mod_event_at_slot(int slot) const {
    for (const ModEventInfo& e : mod_events_) {
        if (e.slot == slot) {
            return &e;
        }
    }
    return nullptr;
}

std::string MapRuntime::event_name(int index) const {
    if (index < 0 || index >= kMapEvents) {
        return std::string();
    }
    for (const ModEventInfo& e : mod_events_) {
        if (e.index == index) {
            return e.id;
        }
    }
    return "event_" + std::to_string(index);
}

MapRuntime& map_runtime() {
    static MapRuntime instance;
    return instance;
}

void* MapVariables::block(std::string_view key, std::size_t bytes) {
    for (const std::unique_ptr<Block>& b : blocks_) {
        if (b->key == key) {
            if (bytes > b->bytes.size()) {
                SH_ERR("[MAPVAR] '%.*s': %zu bytes asked, the block has %zu", static_cast<int>(key.size()), key.data(),
                       bytes, b->bytes.size());
                return nullptr;
            }
            return b->bytes.data();
        }
    }
    auto b = std::make_unique<Block>();
    b->key = std::string(key);
    b->bytes.assign(bytes > kMinBlock ? bytes : kMinBlock, 0);
    blocks_.push_back(std::move(b));
    return blocks_.back()->bytes.data();
}

MapVariables& map_variables() {
    static MapVariables instance;
    return instance;
}

cam::CameraRoad camera_zone_of(const ShMapCamera& r) {
    cam::CameraRoad out;
    out.switch_area = cam::Area{r.switchArea[0], r.switchArea[1], r.switchArea[2], r.switchArea[3]};
    out.road_area = cam::Area{r.roadArea[0], r.roadArea[1], r.roadArea[2], r.roadArea[3]};
    // The record's packed widths: flags 8 bits, area size 2, road type 3, Y move 3, lens flare 4 (all unsigned),
    // camera move 4 bits signed.
    out.flags = r.flags;
    out.area_size = static_cast<cam::AreaSize>(r.areaSizeType & 0x3);
    out.road_type = static_cast<cam::RoadType>(r.roadType & 0x7);
    out.move_y_type = static_cast<std::uint8_t>(r.moveYType & 0x7);
    out.road_max_y = r.roadMaxY;
    out.road_min_y = r.roadMinY;
    out.watch_offset_y = r.watchOffsetY;
    out.lens_flare = static_cast<std::uint8_t>(r.lensFlare & 0xF);
    out.camera_move = static_cast<cam::CameraMove>(static_cast<std::int8_t>(static_cast<std::uint8_t>(r.cameraMoveType) << 4) >> 4);
    out.fix_angle_x = r.fixAngleX;
    out.fix_angle_y = r.fixAngleY;
    return out;
}

std::vector<cam::CameraRoad> camera_zones_of(const ShMapCamera* records, std::size_t count) {
    std::vector<cam::CameraRoad> zones;
    for (std::size_t i = 0; i < count && (records[i].flags & cam::road_flags::end_marker) == 0; ++i) {
        zones.push_back(camera_zone_of(records[i]));
    }
    return zones;
}

}  // namespace sh::maps
