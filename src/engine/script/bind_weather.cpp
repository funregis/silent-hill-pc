// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// sh.weather.zones() -> {name, ...}
// sh.weather.zone(name) -> {name=, kind=, enabled=, area={x0, z0, x1, z1}} | nil
// sh.weather.zone_enabled(name) -> bool | nil
// sh.weather.zone_set_enabled(name, enabled) -> true | nil, err
// sh.weather.zone_set_kind(name, kind) -> true | nil, err
// sh.weather.zone_at(x, y, z) -> name | nil
// The weather zones of the loaded map (maps/<map>/weather_zones.json) by name. A name without ':' from a mod's
// script is the mod's own zone first. A zone's state is event flags (weather_zones.h, zone_flag): what a script sets
// is saved and shared in a co-op game like any other flag.

#include "engine/script/bind_weather.h"

#include "engine/script/bind_flags.h"
#include "engine/script/caller_mod.h"
#include "engine/script/host_interfaces.h"
#include "engine/script/script_host.h"
#include "engine/world/weather_zones.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace sh::script {

namespace {

namespace sw = sh::world;

int fail(lua_State* L, const std::string& why) {
    lua_pushnil(L);
    lua_pushstring(L, why.c_str());
    return 2;
}

Host* host_of(lua_State* L) { return static_cast<Host*>(lua_touserdata(L, lua_upvalueindex(1))); }

int flag_number(lua_State* L, const std::string& name) {
    const auto find = host_of(L)->game_api().flag_number;
    return find != nullptr ? find(name.c_str()) : -1;
}

bool flag_read(lua_State* L, const std::string& name) {
    const int flag = flag_number(L, name);
    if (flag < 0) return false;
    if (FlagsHost* h = flags_host()) return h->get(flag) != 0;
    const auto get = host_of(L)->game_api().flag_get;
    return get != nullptr && get(flag) != 0;
}

// The zones as the flags have them now: a script reads what it has just set.
void follow(lua_State* L) {
    sw::weather_zones().follow_flags([L](const std::string& name) { return flag_read(L, name); });
}

// Writes a zone's flags; false when the game has no such flag (a zone of the base data has none).
bool write(lua_State* L, const std::vector<std::pair<std::string, bool>>& flags) {
    for (const auto& [name, value] : flags) {
        const int flag = flag_number(L, name);
        if (flag < 0) return false;
        if (FlagsHost* h = flags_host()) {
            value ? h->set(flag) : h->clear(flag);
        } else if (const auto set = host_of(L)->game_api().flag_set) {
            set(flag, value ? 1 : 0);
        } else {
            return false;
        }
    }
    follow(L);
    return true;
}

constexpr const char* kNoFlags = "the zone has no flags to keep its state (only a mod's own zones have)";

// The zone a script names: its own mod's first when the name has no namespace.
const sw::WeatherZone* named(lua_State* L, int arg, std::string* id) {
    const std::string name = luaL_checkstring(L, arg);
    const sw::WeatherZone* zone = nullptr;
    if (name.find(':') == std::string::npos)
        if (const std::string mod = caller_mod(L); !mod.empty()) zone = sw::weather_zones().find(mod + ":" + name);
    if (zone == nullptr) zone = sw::weather_zones().find(name);
    *id = zone != nullptr ? zone->id : name;
    if (zone != nullptr) {
        follow(L);
        zone = sw::weather_zones().find(*id);
    }
    return zone;
}

int l_zones(lua_State* L) {
    lua_newtable(L);
    int n = 0;
    for (const sw::WeatherZone& z : sw::weather_zones().zones()) {
        lua_pushstring(L, z.id.c_str());
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

int l_zone(lua_State* L) {
    std::string id;
    const sw::WeatherZone* z = named(L, 1, &id);
    if (z == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushstring(L, z->id.c_str());
    lua_setfield(L, -2, "name");
    lua_pushstring(L, sw::zone_kind_name(z->kind));
    lua_setfield(L, -2, "kind");
    lua_pushboolean(L, z->enabled);
    lua_setfield(L, -2, "enabled");
    lua_newtable(L);
    int n = 0;
    for (const std::int32_t v : {z->x0, z->z0, z->x1, z->z1}) {
        lua_pushinteger(L, v);
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "area");
    return 1;
}

int l_zone_enabled(lua_State* L) {
    std::string id;
    const sw::WeatherZone* z = named(L, 1, &id);
    if (z == nullptr) {
        lua_pushnil(L);
    } else {
        lua_pushboolean(L, z->enabled);
    }
    return 1;
}

int l_zone_set_enabled(lua_State* L) {
    std::string id;
    const sw::WeatherZone* z = named(L, 1, &id);
    if (z == nullptr) return fail(L, "no weather zone '" + id + "' on this map");
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    if (!write(L, sw::WeatherZones::flags_for_enabled(*z, lua_toboolean(L, 2) != 0))) return fail(L, kNoFlags);
    lua_pushboolean(L, 1);
    return 1;
}

int l_zone_set_kind(lua_State* L) {
    std::string id;
    const sw::WeatherZone* z = named(L, 1, &id);
    if (z == nullptr) return fail(L, "no weather zone '" + id + "' on this map");
    const std::optional<sw::ZoneKind> kind = sw::zone_kind_of(luaL_checkstring(L, 2));
    if (!kind) return fail(L, "a zone's kind is \"none\", \"snow\", \"rain\" or \"weather\"");
    if (!write(L, sw::WeatherZones::flags_for_kind(*z, *kind))) return fail(L, kNoFlags);
    lua_pushboolean(L, 1);
    return 1;
}

int l_zone_at(lua_State* L) {
    const sw::ZonePoint at{static_cast<std::int32_t>(luaL_checkinteger(L, 1)),
                           static_cast<std::int32_t>(luaL_checkinteger(L, 2)),
                           static_cast<std::int32_t>(luaL_checkinteger(L, 3))};
    follow(L);
    if (const sw::WeatherZone* z = sw::weather_zones().at(at)) {
        lua_pushstring(L, z->id.c_str());
    } else {
        lua_pushnil(L);
    }
    return 1;
}

}  // namespace

void install_weather_family(lua_State* L, Host* host) {
    if (lua_getfield(L, -1, "weather") != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, "weather");
    }
    for (const auto& f : {std::pair<const char*, lua_CFunction>{"zones", l_zones},
                          {"zone", l_zone},
                          {"zone_enabled", l_zone_enabled},
                          {"zone_set_enabled", l_zone_set_enabled},
                          {"zone_set_kind", l_zone_set_kind},
                          {"zone_at", l_zone_at}}) {
        lua_pushlightuserdata(L, host);
        lua_pushcclosure(L, f.second, 1);
        lua_setfield(L, -2, f.first);
    }
    lua_pop(L, 1);
}

}  // namespace sh::script
