// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// Weather zones of a map (maps/<map>/weather_zones.json, merged by "id"): boxes that decide where the snow and the
// rain are seen, flake by flake, over what the map's rooms say (particles.json "hidden_rooms"). A zone of the kind
// "none" has no weather inside, and from inside it the weather outside is seen only through its openings; a zone of
// the kind "snow", "rain" or "weather" has that weather inside whatever the room around it hides. The room number
// keeps deciding everything else (sounds, steps). The zones of the loaded map are kept here; a map without the file
// has none and its weather is the map's own.
//
// What changes while the game runs lives in event flags, so saves and a co-op game carry it like any other flag:
// every zone has flags of its own (zone_flag), which sh.weather.zone_set_enabled and zone_set_kind write, and may
// name story flags it follows ("enabled_when", "disabled_when").
#pragma once

#include <array>
#include <functional>
#include <utility>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "formats/common/status.h"

namespace sh::world {

// A place of the world, Q12 (y grows down).
struct ZonePoint {
    std::int32_t x = 0, y = 0, z = 0;
};

enum class ZoneKind : std::uint8_t { None, Snow, Rain, Weather };
// "none", "snow", "rain", "weather".
const char* zone_kind_name(ZoneKind kind);
std::optional<ZoneKind> zone_kind_of(std::string_view name);

struct WeatherZone {
    std::string id;                               // "<mod id>:<name>"
    std::int32_t x0 = 0, z0 = 0, x1 = 0, z1 = 0;  // Q12, x0 < x1, z0 < z1
    bool has_height = false;                      // false: every height
    std::int32_t top = 0, bottom = 0;             // Q12, y down: top < bottom
    // What the flags say now (WeatherZones::follow_flags); `listed_*` is what the file says.
    ZoneKind kind = ZoneKind::None;
    bool enabled = true;
    ZoneKind listed_kind = ZoneKind::None;
    bool listed_enabled = true;
    // Event flags by name: on only while every one of the first is set and every one of the second is clear.
    std::vector<std::string> enabled_when, disabled_when;
    // Lines on the ground (ax, az, bx, bz, Q12) on the zone's walls: a window, a door. From inside a "none" zone
    // the weather outside is drawn where the line of sight to it passes over one of them.
    std::vector<std::array<std::int32_t, 4>> openings;

    bool holds(const ZonePoint& point) const {
        return point.x >= x0 && point.x < x1 && point.z >= z0 && point.z < z1 &&
               (!has_height || (point.y >= top && point.y < bottom));
    }
};

// The event flag that keeps one part of a zone's state: "<mod>:weather_<zone>_<state>" for the zone "<mod>:<zone>".
// The states: "off" switches a zone off that the file lists as on, "on" one it lists as off; "none", "snow", "rain"
// and "weather" give it that kind instead of the file's (the first one set, in that order).
inline constexpr const char* kZoneFlagStates[] = {"off", "on", "none", "snow", "rain", "weather"};
std::string zone_flag(std::string_view zone_id, std::string_view state);

// {"zones": [{"id", "area": [x0, z0, x1, z1], "kind", "height": [top, bottom], "enabled", "enabled_when",
// "disabled_when", "openings": [[[x, z], [x, z]], ...]}]}, metres. A record that is wrong fails the file.
Result<std::vector<WeatherZone>> parse_weather_zones(std::string_view json_text);

// What the zones say about one particle of the snow (`snow`) or of the rain at a world point, seen from `camera`.
enum class ZoneVerdict : std::uint8_t {
    Rooms,  // no zone has a say: the map's rooms decide, as on a map without zones
    Hide,
    Show,  // drawn, whatever the room hides
};
ZoneVerdict zone_verdict(std::span<const WeatherZone> zones, bool snow, const ZonePoint& point,
                         const ZonePoint& camera);

// The zones of the loaded map.
class WeatherZones {
public:
    // Replaces the zones (a map load, the editor).
    void set(std::vector<WeatherZone> zones);
    std::span<const WeatherZone> zones() const { return zones_; }
    const WeatherZone* find(std::string_view id) const;
    // Works out every zone's state from the event flags (`flag_set` by name; an unknown flag is clear).
    void follow_flags(const std::function<bool(const std::string&)>& flag_set);
    // The flags to write, name and value, for a zone to be on or off, or of a kind.
    static std::vector<std::pair<std::string, bool>> flags_for_enabled(const WeatherZone& zone, bool enabled);
    static std::vector<std::pair<std::string, bool>> flags_for_kind(const WeatherZone& zone, ZoneKind kind);
    // The enabled zone a point is in (the last listed of several), or null.
    const WeatherZone* at(const ZonePoint& point) const;

private:
    std::vector<WeatherZone> zones_;
};
WeatherZones& weather_zones();

}  // namespace sh::world
