// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/world/weather_zones.h"

#include <algorithm>
#include <cmath>

#include "formats/common/json.h"

namespace sh::world {

namespace {

constexpr const char* kKinds[] = {"none", "snow", "rain", "weather"};

bool metres(const json::Value* list, std::size_t count, std::int32_t* out) {
    if (list == nullptr || !list->is_array() || list->array().size() != count) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const json::Value& v = list->array()[i];
        if (!v.is_number() || std::fabs(v.number()) > 2000.0) return false;
        out[i] = static_cast<std::int32_t>(v.number() * 4096.0);
    }
    return true;
}

// The segments a-b and c-d on the ground cross.
bool crosses(std::int64_t ax, std::int64_t az, std::int64_t bx, std::int64_t bz, std::int64_t cx, std::int64_t cz,
             std::int64_t dx, std::int64_t dz) {
    const auto side = [](std::int64_t px, std::int64_t pz, std::int64_t qx, std::int64_t qz, std::int64_t rx,
                         std::int64_t rz) {
        const std::int64_t v = (qx - px) * (rz - pz) - (qz - pz) * (rx - px);
        return v > 0 ? 1 : v < 0 ? -1 : 0;
    };
    return side(ax, az, bx, bz, cx, cz) != side(ax, az, bx, bz, dx, dz) &&
           side(cx, cz, dx, dz, ax, az) != side(cx, cz, dx, dz, bx, bz);
}

bool gives(const WeatherZone& z, bool snow) {
    return z.kind == ZoneKind::Weather || z.kind == (snow ? ZoneKind::Snow : ZoneKind::Rain);
}

}  // namespace

std::string zone_flag(std::string_view zone_id, std::string_view state) {
    const std::size_t colon = zone_id.find(':');
    std::string name;
    if (colon != std::string_view::npos) name.assign(zone_id.substr(0, colon + 1));
    name += "weather_";
    name += zone_id.substr(colon == std::string_view::npos ? 0 : colon + 1);
    name += '_';
    name += state;
    return name;
}

const char* zone_kind_name(ZoneKind kind) { return kKinds[static_cast<int>(kind)]; }

std::optional<ZoneKind> zone_kind_of(std::string_view name) {
    for (int i = 0; i < 4; ++i)
        if (name == kKinds[i]) return static_cast<ZoneKind>(i);
    return std::nullopt;
}

Result<std::vector<WeatherZone>> parse_weather_zones(std::string_view json_text) {
    using R = Result<std::vector<WeatherZone>>;
    const Result<json::Value> parsed = json::parse(json_text);
    if (!parsed) return R::fail(parsed.error());
    std::vector<WeatherZone> out;
    const json::Value* list = parsed.value().find("zones");
    if (list == nullptr) return R::ok(std::move(out));
    if (!list->is_array()) return R::fail("\"zones\" is a list");
    for (const json::Value& v : list->array()) {
        WeatherZone z;
        const json::Value* id = v.find("id");
        if (id == nullptr || !id->is_string() || id->string().empty()) return R::fail("a zone needs an \"id\"");
        z.id = id->string();
        const auto bad = [&z](const char* what) { return R::fail("zone " + z.id + ": " + what); };
        std::int32_t area[4];
        if (!metres(v.find("area"), 4, area) || area[0] >= area[2] || area[1] >= area[3])
            return bad("\"area\" is [x0, z0, x1, z1] in metres, x0 < x1 and z0 < z1");
        z.x0 = area[0], z.z0 = area[1], z.x1 = area[2], z.z1 = area[3];
        if (const json::Value* kind = v.find("kind")) {
            const std::optional<ZoneKind> k = kind->is_string() ? zone_kind_of(kind->string()) : std::nullopt;
            if (!k) return bad("\"kind\" is \"none\", \"snow\", \"rain\" or \"weather\"");
            z.kind = z.listed_kind = *k;
        }
        if (const json::Value* height = v.find("height")) {
            std::int32_t h[2];
            if (!metres(height, 2, h) || h[0] >= h[1])
                return bad("\"height\" is [top, bottom] in metres (y grows down: top < bottom)");
            z.has_height = true;
            z.top = h[0], z.bottom = h[1];
        }
        if (const json::Value* enabled = v.find("enabled")) {
            if (!enabled->is_bool()) return bad("\"enabled\" is true or false");
            z.enabled = z.listed_enabled = enabled->boolean();
        }
        for (const char* key : {"enabled_when", "disabled_when"}) {
            const json::Value* flags = v.find(key);
            if (flags == nullptr) continue;
            std::vector<std::string>& names = key[0] == 'e' ? z.enabled_when : z.disabled_when;
            if (flags->is_string()) {
                names.push_back(flags->string());
            } else if (flags->is_array()) {
                for (const json::Value& f : flags->array()) {
                    if (!f.is_string()) return bad("\"enabled_when\" and \"disabled_when\" are a flag name or a list");
                    names.push_back(f.string());
                }
            } else {
                return bad("\"enabled_when\" and \"disabled_when\" are a flag name or a list");
            }
        }
        if (const json::Value* openings = v.find("openings")) {
            if (!openings->is_array()) return bad("\"openings\" is a list of lines [[x, z], [x, z]]");
            for (const json::Value& line : openings->array()) {
                std::array<std::int32_t, 4> q{};
                if (!line.is_array() || line.array().size() != 2 || !metres(&line.array()[0], 2, q.data()) ||
                    !metres(&line.array()[1], 2, q.data() + 2))
                    return bad("an opening is a line [[x, z], [x, z]] in metres");
                z.openings.push_back(q);
            }
        }
        out.push_back(std::move(z));
    }
    return R::ok(std::move(out));
}

ZoneVerdict zone_verdict(std::span<const WeatherZone> zones, bool snow, const ZonePoint& point,
                         const ZonePoint& camera) {
    if (zones.empty()) return ZoneVerdict::Rooms;
    // The last listed zone a place is in speaks for it.
    const WeatherZone* of_point = nullptr;
    const WeatherZone* of_camera = nullptr;
    for (const WeatherZone& z : zones) {
        if (!z.enabled) continue;
        if (z.holds(point)) of_point = &z;
        if (z.holds(camera)) of_camera = &z;
    }
    if (of_point != nullptr && !gives(*of_point, snow)) return ZoneVerdict::Hide;
    // From inside a zone without weather the outside is seen through its openings only.
    if (of_camera != nullptr && of_camera != of_point && of_camera->kind == ZoneKind::None) {
        for (const std::array<std::int32_t, 4>& o : of_camera->openings)
            if (crosses(camera.x, camera.z, point.x, point.z, o[0], o[1], o[2], o[3])) return ZoneVerdict::Show;
        return ZoneVerdict::Hide;
    }
    return of_point != nullptr ? ZoneVerdict::Show : ZoneVerdict::Rooms;
}

void WeatherZones::set(std::vector<WeatherZone> zones) { zones_ = std::move(zones); }

const WeatherZone* WeatherZones::find(std::string_view id) const {
    for (const WeatherZone& z : zones_)
        if (z.id == id) return &z;
    return nullptr;
}

void WeatherZones::follow_flags(const std::function<bool(const std::string&)>& flag_set) {
    for (WeatherZone& z : zones_) {
        z.enabled = z.listed_enabled ? !flag_set(zone_flag(z.id, "off")) : flag_set(zone_flag(z.id, "on"));
        for (const std::string& f : z.enabled_when) z.enabled = z.enabled && flag_set(f);
        for (const std::string& f : z.disabled_when) z.enabled = z.enabled && !flag_set(f);
        z.kind = z.listed_kind;
        for (int k = 3; k >= 0; --k)
            if (flag_set(zone_flag(z.id, kKinds[k]))) z.kind = static_cast<ZoneKind>(k);
    }
}

std::vector<std::pair<std::string, bool>> WeatherZones::flags_for_enabled(const WeatherZone& zone, bool enabled) {
    return {{zone_flag(zone.id, "off"), zone.listed_enabled && !enabled},
            {zone_flag(zone.id, "on"), !zone.listed_enabled && enabled}};
}

std::vector<std::pair<std::string, bool>> WeatherZones::flags_for_kind(const WeatherZone& zone, ZoneKind kind) {
    std::vector<std::pair<std::string, bool>> out;
    // The file's own kind needs no flag: all four clear.
    for (int k = 0; k < 4; ++k)
        out.emplace_back(zone_flag(zone.id, kKinds[k]), static_cast<ZoneKind>(k) == kind && kind != zone.listed_kind);
    return out;
}

const WeatherZone* WeatherZones::at(const ZonePoint& point) const {
    const WeatherZone* found = nullptr;
    for (const WeatherZone& z : zones_)
        if (z.enabled && z.holds(point)) found = &z;
    return found;
}

WeatherZones& weather_zones() {
    static WeatherZones zones;
    return zones;
}

}  // namespace sh::world
