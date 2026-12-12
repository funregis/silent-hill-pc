// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/coop/coop_rules.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

#include "formats/common/json.h"

namespace sh::coop {

namespace {

using sh::json::Value;

struct Reader {
    std::string error;

    void fail(const Value& at, const std::string& what) {
        if (error.empty()) error = "line " + std::to_string(at.line()) + ": " + what;
    }

    void keys(const Value& object, std::initializer_list<std::string_view> allowed, const char* where) {
        if (!object.is_object()) {
            fail(object, std::string(where) + " is not an object");
            return;
        }
        for (const Value::Member& m : object.members()) {
            if (m.first == "description" || m.first.starts_with("_")) continue;
            bool known = false;
            for (std::string_view k : allowed) known = known || m.first == k;
            if (!known) fail(m.second, std::string(where) + ": unknown key \"" + m.first + "\"");
        }
    }

    std::string text(const Value& object, const char* key, std::string fallback) {
        const Value* v = object.find(key);
        if (v == nullptr) return fallback;
        if (!v->is_string()) {
            fail(*v, std::string("\"") + key + "\" is not a string");
            return fallback;
        }
        return v->string();
    }

    int integer(const Value& object, const char* key, int fallback, int lo, int hi) {
        const Value* v = object.find(key);
        if (v == nullptr) return fallback;
        if (!v->is_integer() || v->integer() < lo || v->integer() > hi) {
            fail(*v, std::string("\"") + key + "\" must be a whole number from " + std::to_string(lo) + " to " +
                         std::to_string(hi));
            return fallback;
        }
        return static_cast<int>(v->integer());
    }

    // Metres in the file, Q12 inside (truncated as the game's Q12() is).
    std::int32_t metres(const Value& object, const char* key, std::int32_t fallback) {
        const Value* v = object.find(key);
        if (v == nullptr) return fallback;
        if (!v->is_number() || v->number() < 0 || v->number() > 1000) {
            fail(*v, std::string("\"") + key + "\" must be metres from 0 to 1000");
            return fallback;
        }
        return static_cast<std::int32_t>(v->number() * 4096.0);
    }

    // Seconds in the file, milliseconds inside.
    int milliseconds(const Value& object, const char* key, int fallback) {
        const Value* v = object.find(key);
        if (v == nullptr) return fallback;
        if (!v->is_number() || v->number() < 0 || v->number() > 60) {
            fail(*v, std::string("\"") + key + "\" must be seconds from 0 to 60");
            return fallback;
        }
        return static_cast<int>(std::lround(v->number() * 1000.0));
    }

    // A list of percents a host picks among: whole numbers from 1 to 1000, rising.
    std::vector<int> percent_steps(const Value& object, const char* key, std::vector<int> fallback) {
        const Value* v = object.find(key);
        if (v == nullptr) return fallback;
        std::vector<int> steps;
        if (v->is_array()) {
            for (const Value& e : v->array()) {
                if (!e.is_integer() || e.integer() < 1 || e.integer() > 1000 ||
                    (!steps.empty() && e.integer() <= steps.back())) {
                    steps.clear();
                    break;
                }
                steps.push_back(static_cast<int>(e.integer()));
            }
        }
        if (steps.empty()) {
            fail(*v, std::string("\"") + key + "\" must list rising whole numbers from 1 to 1000");
            return fallback;
        }
        return steps;
    }

    bool boolean(const Value& object, const char* key, bool fallback) {
        const Value* v = object.find(key);
        if (v == nullptr) return fallback;
        if (!v->is_bool()) {
            fail(*v, std::string("\"") + key + "\" is not true or false");
            return fallback;
        }
        return v->boolean();
    }
};

EventPlay play_or(Reader& r, const Value& v, EventPlay fallback) {
    if (!v.is_string()) {
        r.fail(v, "an event's play is \"local\", \"gather\" or \"door\"");
        return fallback;
    }
    const std::optional<EventPlay> p = event_play_from_name(v.string());
    if (!p) r.fail(v, "unknown event play \"" + v.string() + "\"");
    return p.value_or(fallback);
}

EventRule event_rule_of(Reader& r, const Value& v, EventRule fallback) {
    r.keys(v, {"play", "radius_m", "hide_partners"}, "event");
    EventRule e = fallback;
    if (const Value* play = v.find("play")) e.play = play_or(r, *play, e.play);
    e.radius = r.metres(v, "radius_m", e.radius);
    e.hide_partners = r.boolean(v, "hide_partners", e.hide_partners);
    return e;
}

}  // namespace

const char* role_name(ItemRole role) {
    switch (role) {
        case ItemRole::Consumable: return "consumable";
        case ItemRole::Weapon: return "weapon";
        case ItemRole::Story: return "story";
        case ItemRole::Tool: return "tool";
    }
    return "story";
}

std::optional<ItemRole> role_from_name(std::string_view name) {
    if (name == "consumable") return ItemRole::Consumable;
    if (name == "weapon") return ItemRole::Weapon;
    if (name == "story") return ItemRole::Story;
    if (name == "tool") return ItemRole::Tool;
    return std::nullopt;
}

std::optional<EventPlay> event_play_from_name(std::string_view name) {
    if (name == "local") return EventPlay::Local;
    if (name == "gather") return EventPlay::Gather;
    if (name == "door") return EventPlay::Door;
    return std::nullopt;
}

const Playable* Rules::playable(std::string_view id) const {
    for (const Playable& p : characters) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

Result<Rules> parse_rules(std::string_view text) {
    const Result<Value> parsed = sh::json::parse(text);
    if (!parsed) return Result<Rules>::fail(parsed.error());
    const Value& root = parsed.value();
    Reader r;
    r.keys(root,
           {"format", "max_players", "characters", "host_character", "joiner_character", "starting_kit", "new_game",
            "roles_by_group", "default_role", "hand_over_radius_m", "events", "revive", "network", "player_radius_m",
            "late_join", "friendly_fire_percent", "friendly_fire_steps", "monster_health_percent",
            "monster_health_steps", "own_flags", "monster_target", "push", "death_drops", "door_sound"},
           "coop.json");
    Rules rules;
    rules.max_players = r.integer(root, "max_players", rules.max_players, 1, 16);
    if (const Value* chars = root.find("characters")) {
        if (!chars->is_array()) r.fail(*chars, "\"characters\" is not a list");
        for (const Value& c : chars->array()) {
            r.keys(c, {"id", "chara", "label", "unique", "map_hue"}, "character");
            Playable p;
            p.id = r.text(c, "id", "");
            p.chara = r.text(c, "chara", p.id);
            p.label = r.text(c, "label", p.id);
            p.unique = r.boolean(c, "unique", false);
            if (const Value* hue = c.find("map_hue")) {
                if (!hue->is_number() || hue->number() < 0.0 || hue->number() >= 360.0) {
                    r.fail(*hue, "\"map_hue\" is a turn of the hue in degrees, 0 to 359");
                } else {
                    p.map_hue = static_cast<float>(hue->number());
                }
            }
            if (p.id.empty()) r.fail(c, "a character needs an \"id\"");
            rules.characters.push_back(std::move(p));
        }
    }
    rules.host_character = r.text(root, "host_character", rules.host_character);
    rules.joiner_character = r.text(root, "joiner_character", rules.joiner_character);
    if (const Value* kit = root.find("starting_kit")) {
        if (!kit->is_array()) r.fail(*kit, "\"starting_kit\" is not a list");
        for (const Value& k : kit->array()) {
            r.keys(k, {"item", "count"}, "starting_kit entry");
            KitItem item;
            item.item = r.text(k, "item", "");
            item.count = k.find("count") != nullptr ? r.integer(k, "count", 1, 1, 999) : 0;
            if (item.item.empty()) r.fail(k, "a kit entry needs an \"item\"");
            rules.starting_kit.push_back(std::move(item));
        }
    }
    if (const Value* start = root.find("new_game")) {
        r.keys(*start, {"description", "map", "point", "flags", "paper_maps"}, "new_game");
        rules.start_map = r.text(*start, "map", rules.start_map);
        rules.start_point = r.integer(*start, "point", rules.start_point, -1, 255);
        if (const Value* flags = start->find("flags")) {
            if (!flags->is_array()) r.fail(*flags, "\"flags\" is a list of flag names");
            for (const Value& f : flags->array()) {
                if (!f.is_string() || f.string().empty()) {
                    r.fail(f, "a flag is a name of gamedata/flags");
                    continue;
                }
                rules.start_flags.push_back(f.string());
            }
        }
        if (const Value* pages = start->find("paper_maps")) {
            if (!pages->is_array()) r.fail(*pages, "\"paper_maps\" is a list of paper map pages");
            for (const Value& p : pages->array()) {
                if (!p.is_string() || p.string().empty()) {
                    r.fail(p, "a paper map page is a name of paper_maps.json");
                    continue;
                }
                rules.start_paper_maps.push_back(p.string());
            }
        }
    }
    if (const Value* own = root.find("own_flags")) {
        if (!own->is_array()) r.fail(*own, "\"own_flags\" is a list of flag names");
        for (const Value& f : own->array()) {
            if (!f.is_string() || f.string().empty()) {
                r.fail(f, "a flag is a name of gamedata/flags");
                continue;
            }
            rules.own_flags.push_back(f.string());
        }
    }
    if (const Value* groups = root.find("roles_by_group")) {
        if (!groups->is_object()) r.fail(*groups, "\"roles_by_group\" is not an object");
        for (const Value::Member& m : groups->members()) {
            if (m.first == "description") continue;
            const std::optional<ItemRole> role =
                m.second.is_string() ? role_from_name(m.second.string()) : std::nullopt;
            if (!role) {
                r.fail(m.second, "a role is consumable, weapon, story or tool");
                continue;
            }
            rules.roles_by_group[m.first] = *role;
        }
    }
    if (const Value* d = root.find("default_role")) {
        const std::optional<ItemRole> role = d->is_string() ? role_from_name(d->string()) : std::nullopt;
        if (!role) r.fail(*d, "\"default_role\" is consumable, weapon, story or tool");
        rules.default_role = role.value_or(rules.default_role);
    }
    rules.hand_over_radius = r.metres(root, "hand_over_radius_m", rules.hand_over_radius);
    rules.player_radius = r.metres(root, "player_radius_m", rules.player_radius);
    rules.friendly_fire_steps = r.percent_steps(root, "friendly_fire_steps", rules.friendly_fire_steps);
    rules.friendly_fire_percent = r.integer(root, "friendly_fire_percent", rules.friendly_fire_percent,
                                            rules.friendly_fire_steps.front(), rules.friendly_fire_steps.back());
    rules.monster_health_steps = r.percent_steps(root, "monster_health_steps", rules.monster_health_steps);
    rules.monster_health_percent = r.integer(root, "monster_health_percent", rules.monster_health_percent,
                                             rules.monster_health_steps.front(), rules.monster_health_steps.back());
    // A mod that lists other steps alone keeps a default among them.
    rules.friendly_fire_percent =
        std::clamp(rules.friendly_fire_percent, rules.friendly_fire_steps.front(), rules.friendly_fire_steps.back());
    rules.monster_health_percent =
        std::clamp(rules.monster_health_percent, rules.monster_health_steps.front(), rules.monster_health_steps.back());
    if (const Value* mt = root.find("monster_target")) {
        r.keys(*mt,
               {"distance_weight", "wounded_m", "attacker_m", "attacker_s", "switch_margin_m", "hold_s", "hunt_s",
                "hunt_m", "copy_follow_s", "copy_catch_s"},
               "monster_target");
        TargetRule& t = rules.monster_target;
        if (const Value* w = mt->find("distance_weight")) {
            // Without the distance a monster would cross the town for a wounded player.
            if (!w->is_number() || w->number() < 0.1 || w->number() > 10) {
                r.fail(*w, "\"distance_weight\" must be a number from 0.1 to 10");
            } else {
                t.distance_weight = w->number();
            }
        }
        t.wounded_bonus = r.metres(*mt, "wounded_m", t.wounded_bonus);
        t.attacker_bonus = r.metres(*mt, "attacker_m", t.attacker_bonus);
        t.switch_margin = r.metres(*mt, "switch_margin_m", t.switch_margin);
        t.attacker_ms = r.milliseconds(*mt, "attacker_s", t.attacker_ms);
        t.hold_ms = r.milliseconds(*mt, "hold_s", t.hold_ms);
        t.hunt_ms = r.milliseconds(*mt, "hunt_s", t.hunt_ms);
        t.hunt_radius = r.metres(*mt, "hunt_m", t.hunt_radius);
        t.copy_follow_ms = r.milliseconds(*mt, "copy_follow_s", t.copy_follow_ms);
        t.copy_catch_ms = r.milliseconds(*mt, "copy_catch_s", t.copy_catch_ms);
    }
    if (const Value* ev = root.find("events")) {
        r.keys(*ev, {"by_shape", "by_handler", "map_door", "hide_partners_in_scenes", "wait_message"}, "events");
        if (const Value* by = ev->find("by_shape"); by != nullptr && by->is_object()) {
            for (const Value::Member& m : by->members()) {
                if (m.first != "description") rules.play_by_shape[m.first] = play_or(r, m.second, EventPlay::Local);
            }
        }
        if (const Value* by = ev->find("by_handler"); by != nullptr && by->is_object()) {
            for (const Value::Member& m : by->members()) {
                if (m.first != "description") rules.play_by_handler[m.first] = play_or(r, m.second, EventPlay::Local);
            }
        }
        if (const Value* door = ev->find("map_door")) rules.map_door = event_rule_of(r, *door, rules.map_door);
        rules.hide_partners_in_scenes = r.boolean(*ev, "hide_partners_in_scenes", rules.hide_partners_in_scenes);
        rules.wait_message = r.text(*ev, "wait_message", rules.wait_message);
    }
    rules.death_drops = r.boolean(root, "death_drops", rules.death_drops);
    if (const Value* push = root.find("push")) {
        r.keys(*push, {"enabled", "speed_mps", "reach_m"}, "push");
        rules.push_enabled = r.boolean(*push, "enabled", rules.push_enabled);
        rules.push_speed = r.metres(*push, "speed_mps", rules.push_speed);
        rules.push_reach = r.metres(*push, "reach_m", rules.push_reach);
    }
    if (const Value* door = root.find("door_sound")) {
        r.keys(*door, {"full_m", "silent_m"}, "door_sound");
        rules.door_sound_full = r.metres(*door, "full_m", rules.door_sound_full);
        rules.door_sound_silent = std::max(rules.door_sound_full + 1, r.metres(*door, "silent_m", rules.door_sound_silent));
    }
    if (const Value* late = root.find("late_join")) {
        r.keys(*late, {"weapons", "tools"}, "late_join");
        rules.late_weapons = r.boolean(*late, "weapons", rules.late_weapons);
        rules.late_tools = r.boolean(*late, "tools", rules.late_tools);
    }
    if (const Value* rv = root.find("revive")) {
        r.keys(*rv, {"question", "health_percent", "health_steps"}, "revive");
        rules.revive_question = r.text(*rv, "question", rules.revive_question);
        rules.revive_health_steps = r.percent_steps(*rv, "health_steps", rules.revive_health_steps);
        if (rules.revive_health_steps.back() > 100) {
            r.fail(*rv->find("health_steps"), "\"health_steps\" of revive go up to 100");
        }
        rules.revive_health_percent = r.integer(*rv, "health_percent", rules.revive_health_percent, 1, 100);
        // A mod that lists other steps alone keeps a default among them.
        rules.revive_health_percent = std::clamp(rules.revive_health_percent, rules.revive_health_steps.front(),
                                                 rules.revive_health_steps.back());
    }
    if (const Value* net = root.find("network")) {
        r.keys(*net,
               {"pose_every_ticks", "enemies_every_ticks", "checksum_every_ticks", "interpolation_ms", "enemy_blend",
                "enemy_snap_m", "host_silent_s", "host_wait_s", "rejoin_s"},
               "network");
        rules.pose_every_ticks = r.integer(*net, "pose_every_ticks", rules.pose_every_ticks, 1, 30);
        rules.enemies_every_ticks = r.integer(*net, "enemies_every_ticks", rules.enemies_every_ticks, 1, 30);
        rules.checksum_every_ticks = r.integer(*net, "checksum_every_ticks", rules.checksum_every_ticks, 10, 3000);
        rules.interpolation_ms = r.integer(*net, "interpolation_ms", rules.interpolation_ms, 0, 1000);
        if (const Value* b = net->find("enemy_blend")) {
            if (!b->is_number() || b->number() <= 0 || b->number() > 1) {
                r.fail(*b, "\"enemy_blend\" is a share from 0 to 1");
            } else {
                rules.enemy_blend = static_cast<std::int32_t>(b->number() * 4096.0);
            }
        }
        rules.enemy_snap_distance = r.metres(*net, "enemy_snap_m", rules.enemy_snap_distance);
        rules.host_silent_ms = r.milliseconds(*net, "host_silent_s", rules.host_silent_ms);
        rules.host_wait_ms = r.milliseconds(*net, "host_wait_s", rules.host_wait_ms);
        rules.rejoin_ms = r.milliseconds(*net, "rejoin_s", rules.rejoin_ms);
        if (rules.host_wait_ms <= rules.host_silent_ms)
            r.fail(*net, "\"host_wait_s\" must be longer than \"host_silent_s\"");
    }
    if (rules.characters.empty()) r.fail(root, "\"characters\" lists no character");
    if (rules.playable(rules.host_character) == nullptr) r.fail(root, "\"host_character\" is not in \"characters\"");
    if (rules.playable(rules.joiner_character) == nullptr) {
        r.fail(root, "\"joiner_character\" is not in \"characters\"");
    }
    if (!r.error.empty()) return Result<Rules>::fail(r.error);
    return Result<Rules>::ok(std::move(rules));
}

Result<MapRules> parse_map_rules(std::string_view text) {
    const Result<Value> parsed = sh::json::parse(text);
    if (!parsed) return Result<MapRules>::fail(parsed.error());
    const Value& root = parsed.value();
    Reader r;
    r.keys(root, {"events"}, "map coop.json");
    MapRules out;
    if (const Value* ev = root.find("events"); ev != nullptr && ev->is_object()) {
        for (const Value::Member& m : ev->members()) {
            if (m.first == "description") continue;
            // The naming rule of the data: a thing has a readable name, never a number of a table.
            if (m.first.empty() || m.first.find_first_not_of("0123456789") == std::string::npos) {
                r.fail(m.second, "an event is named by its handler (MapEvent_...) or a mod's event name, not an index");
                continue;
            }
            out.events[m.first] = event_rule_of(r, m.second, EventRule{});
        }
    }
    if (!r.error.empty()) return Result<MapRules>::fail(r.error);
    return Result<MapRules>::ok(std::move(out));
}

EventRule event_rule(const Rules& rules, const MapRules* map, std::string_view name, std::string_view handler,
                     std::string_view shape, bool loads_map) {
    if (map != nullptr) {
        for (const std::string_view key : {name, handler}) {
            if (key.empty()) continue;
            if (const auto it = map->events.find(key); it != map->events.end()) return it->second;
        }
    }
    EventRule out;
    if (!handler.empty()) {
        if (const auto it = rules.play_by_handler.find(std::string(handler)); it != rules.play_by_handler.end()) {
            out.play = it->second;
            out.hide_partners = out.play == EventPlay::Gather && rules.hide_partners_in_scenes;
            return out;
        }
    }
    if (!shape.empty()) {
        if (const auto it = rules.play_by_shape.find(std::string(shape)); it != rules.play_by_shape.end()) {
            out.play = it->second;
            out.hide_partners = out.play == EventPlay::Gather && rules.hide_partners_in_scenes;
            return out;
        }
    }
    if (loads_map) return rules.map_door;
    return out;
}

double target_score(const TargetRule& rule, std::int32_t x, std::int32_t z, const TargetCandidate& player) {
    constexpr double kFullHealth = 100.0 * 4096;
    const double dx = static_cast<double>(player.x) - x;
    const double dz = static_cast<double>(player.z) - z;
    double score = std::sqrt(dx * dx + dz * dz) * rule.distance_weight;
    const double lost = 1.0 - std::clamp(static_cast<double>(player.health), 0.0, kFullHealth) / kFullHealth;
    score -= lost * rule.wounded_bonus;
    if (player.hurt_it) score -= rule.attacker_bonus;
    return score;
}

std::int32_t copy_health(std::int32_t local, std::int32_t reported, bool rose, bool lived) {
    if (!lived && reported <= 0) return local;
    return rose ? reported : std::min(local, reported);
}

bool copy_died_first(std::int32_t local, std::int32_t reported, bool lived) {
    return lived && reported > 0 && local <= 0;
}

std::int32_t scaled_health(std::int32_t health, int percent) {
    if (health <= 0 || percent == 100) return health;
    const std::int64_t scaled = static_cast<std::int64_t>(health) * percent / 100;
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(scaled, 1, std::numeric_limits<std::int32_t>::max()));
}

int nearest_step(const std::vector<int>& steps, int percent) {
    if (steps.empty()) return percent;
    int best = steps.front();
    for (const int s : steps) {
        if (std::abs(s - percent) < std::abs(best - percent)) best = s;
    }
    return best;
}

int pick_target(const TargetRule& rule, std::int32_t x, std::int32_t z, const std::vector<TargetCandidate>& players,
                int current, std::uint64_t ms_held, bool current_held) {
    // Those in a scene count only when nobody else plays: a scene has no world running under its player.
    for (const bool busy_too : {false, true}) {
        double best = 0, now = 0;
        int chosen = -1;
        bool current_here = false;
        for (const TargetCandidate& p : players) {
            if (p.busy && !busy_too) continue;
            const double s = target_score(rule, x, z, p);
            if (p.player == current) {
                current_here = true;
                now = s;
            }
            if (chosen < 0 || s < best) {
                best = s;
                chosen = p.player;
            }
        }
        if (chosen < 0) continue;
        if (!current_here) return chosen;
        if (current_held || chosen == current) return current;
        const bool clearly = best + rule.switch_margin < now;
        return clearly && ms_held >= static_cast<std::uint64_t>(rule.hold_ms) ? chosen : current;
    }
    return current;
}

bool everyone_near(const std::vector<PlayerSpot>& players, std::int32_t x, std::int32_t z, std::int32_t radius) {
    for (const PlayerSpot& p : players) {
        if (!p.alive) continue;
        if (!p.on_map) return false;
        const double dx = static_cast<double>(p.x) - x;
        const double dz = static_cast<double>(p.z) - z;
        if (dx * dx + dz * dz > static_cast<double>(radius) * radius) return false;
    }
    return true;
}

std::vector<std::string> numbered_names(const std::vector<std::string>& names, std::size_t max_bytes) {
    const auto folded = [](std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    };
    std::map<std::string, int> total;
    for (const std::string& n : names) ++total[folded(n)];
    std::map<std::string, int> seen;
    std::vector<std::string> out;
    out.reserve(names.size());
    for (const std::string& n : names) {
        const std::string key = folded(n);
        if (total[key] < 2) {
            out.push_back(n);
            continue;
        }
        const std::string suffix = " " + std::to_string(++seen[key]);
        std::string base = n;
        while (!base.empty() && base.size() + suffix.size() > max_bytes) {
            // One whole character: its continuation bytes, then the byte that began it.
            unsigned char c = 0;
            do {
                c = static_cast<unsigned char>(base.back());
                base.pop_back();
            } while (!base.empty() && (c & 0xC0) == 0x80);
        }
        out.push_back(base + suffix);
    }
    return out;
}

bool cheat_group(std::string_view group) {
    static constexpr std::string_view kGroups[] = {"cheats", "items", "characters", "story",
                                                   "world",  "debug", "camera",     "coop_debug"};
    for (const std::string_view g : kGroups) {
        if (group == g) return true;
    }
    return false;
}

std::vector<int> named_players(std::string_view word, const std::vector<std::pair<int, std::string>>& players, int self,
                               bool all_allowed) {
    std::vector<int> out;
    if (word.empty()) return out;
    const auto same = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            if (lower(a[i]) != lower(b[i])) return false;
        }
        return true;
    };
    if (all_allowed && same(word, "all")) {
        for (const auto& [index, name] : players) {
            if (index != self) out.push_back(index);
        }
        return out;
    }
    const bool digits = std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; });
    for (const auto& [index, name] : players) {
        if ((digits && word.size() <= 2 && std::to_string(index) == word) || (!digits && same(word, name))) {
            out.push_back(index);
            return out;
        }
    }
    return out;
}

}  // namespace sh::coop
