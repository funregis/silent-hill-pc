// SPDX-License-Identifier: GPL-3.0-or-later

#include "engine/script/bind_coop.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "engine/coop/coop_api.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace sh::script {

namespace {

using sh::coop::Api;

void set_string(lua_State* L, const char* key, const std::string& value) {
    lua_pushlstring(L, value.data(), value.size());
    lua_setfield(L, -2, key);
}

void set_int(lua_State* L, const char* key, lua_Integer value) {
    lua_pushinteger(L, value);
    lua_setfield(L, -2, key);
}

void set_bool(lua_State* L, const char* key, bool value) {
    lua_pushboolean(L, value ? 1 : 0);
    lua_setfield(L, -2, key);
}

int answer(lua_State* L, const Result<void>& r) {
    if (r) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushlstring(L, r.error().data(), r.error().size());
    return 2;
}

int no_session(lua_State* L) {
    lua_pushnil(L);
    lua_pushliteral(L, "this build has no multiplayer");
    return 2;
}

int l_status(lua_State* L) {
    const Api* api = sh::coop::api();
    const sh::coop::Status s = api != nullptr ? api->status() : sh::coop::Status{};
    lua_newtable(L);
    set_string(L, "state", s.state);
    set_bool(L, "host", s.host);
    set_string(L, "code", s.code);
    set_string(L, "address", s.address);
    set_string(L, "path", s.path);
    set_string(L, "error", s.error);
    set_int(L, "ping_ms", s.ping_ms);
    set_int(L, "difficulty", s.difficulty);
    set_string(L, "story", s.story);
    set_int(L, "max_players", s.max_players);
    set_bool(L, "public", s.public_lobby);
    set_bool(L, "cheats", s.allow_cheats);
    set_string(L, "relay", s.relay);
    set_bool(L, "master", s.master);
    set_string(L, "room_name", s.room_name);
    set_bool(L, "locked", s.locked);
    set_string(L, "save", s.save);
    set_bool(L, "lost", s.lost);
    set_string(L, "checkpoint", s.checkpoint);
    set_int(L, "sent", static_cast<lua_Integer>(s.bytes_sent));
    set_int(L, "received", static_cast<lua_Integer>(s.bytes_received));
    lua_createtable(L, static_cast<int>(s.players.size()), 0);
    for (std::size_t i = 0; i < s.players.size(); ++i) {
        const sh::coop::PlayerRow& p = s.players[i];
        lua_newtable(L);
        set_int(L, "index", p.index);
        set_string(L, "name", p.name);
        set_string(L, "character", p.character);
        set_bool(L, "ready", p.ready);
        set_bool(L, "local", p.local);
        set_bool(L, "alive", p.alive);
        set_int(L, "ping_ms", p.ping_ms);
        set_string(L, "map", p.map);
        set_string(L, "path", p.path);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "players");
    lua_createtable(L, static_cast<int>(s.host_mods.size()), 0);
    for (std::size_t i = 0; i < s.host_mods.size(); ++i) {
        const sh::coop::ModRow& m = s.host_mods[i];
        lua_newtable(L);
        set_string(L, "id", m.id);
        set_string(L, "version", m.version);
        set_int(L, "bytes", static_cast<lua_Integer>(m.bytes));
        set_bool(L, "have", m.have);
        set_int(L, "received", static_cast<lua_Integer>(m.received));
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "mods");
    set_string(L, "mods_stage", s.mods_stage);
    set_int(L, "mods_bytes", static_cast<lua_Integer>(s.mods_bytes));
    set_int(L, "mods_received", static_cast<lua_Integer>(s.mods_received));
    set_bool(L, "session_mods", s.session_mods);
    set_bool(L, "closed", s.closed);
    set_string(L, "skip_mode", s.skip_mode);
    set_bool(L, "friendly_fire", s.friendly_fire);
    set_int(L, "friendly_fire_percent", s.friendly_fire_percent);
    set_int(L, "monster_health_percent", s.monster_health_percent);
    set_int(L, "revive_health_percent", s.revive_health_percent);
    set_int(L, "friendly_fire_default", s.friendly_fire_default);
    set_int(L, "monster_health_default", s.monster_health_default);
    set_int(L, "revive_health_default", s.revive_health_default);
    for (const auto& [key, steps] : {std::pair{"friendly_fire_steps", &s.friendly_fire_steps},
                                     std::pair{"monster_health_steps", &s.monster_health_steps},
                                     std::pair{"revive_health_steps", &s.revive_health_steps}}) {
        lua_createtable(L, static_cast<int>(steps->size()), 0);
        for (std::size_t i = 0; i < steps->size(); ++i) {
            lua_pushinteger(L, (*steps)[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, key);
    }
    lua_createtable(L, static_cast<int>(s.banned.size()), 0);
    for (std::size_t i = 0; i < s.banned.size(); ++i) {
        lua_pushlstring(L, s.banned[i].data(), s.banned[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "banned");
    return 1;
}

int l_active(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::string state = api != nullptr ? api->status().state : "off";
    lua_pushboolean(L, state != "off" && state != "failed");
    return 1;
}

int l_download_mods(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->download_mods()) : no_session(L);
}

int l_host(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->host(lua_toboolean(L, 1) != 0)) : no_session(L);
}

int l_join(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->join(luaL_checkstring(L, 1))) : no_session(L);
}

int l_leave(lua_State*) {
    if (Api* api = sh::coop::api()) api->leave();
    return 0;
}

int l_ready(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->set_ready(lua_toboolean(L, 1) != 0)) : no_session(L);
}

int l_character(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->pick_character(luaL_checkstring(L, 1))) : no_session(L);
}

int l_difficulty(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->set_difficulty(static_cast<int>(luaL_checkinteger(L, 1)))) : no_session(L);
}

int l_story(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->set_story(luaL_optstring(L, 1, ""))) : no_session(L);
}

int l_cheats(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->set_cheats(lua_toboolean(L, 1) != 0)) : no_session(L);
}

int l_start(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->start()) : no_session(L);
}

int l_start_save(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->start_save(luaL_checkstring(L, 1))) : no_session(L);
}

int l_continue_game(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->continue_game()) : no_session(L);
}

int l_saves(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<Api::SaveRow> list = api != nullptr ? api->saves() : std::vector<Api::SaveRow>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_string(L, "slot", list[i].slot);
        set_string(L, "location", list[i].location);
        set_int(L, "minutes", list[i].minutes);
        set_int(L, "difficulty", list[i].difficulty);
        set_string(L, "story", list[i].story);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_search(lua_State*) {
    if (Api* api = sh::coop::api()) api->search();
    return 0;
}

int l_games(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<sh::coop::FoundGame> games = api != nullptr ? api->games() : std::vector<sh::coop::FoundGame>{};
    lua_createtable(L, static_cast<int>(games.size()), 0);
    for (std::size_t i = 0; i < games.size(); ++i) {
        const sh::coop::FoundGame& g = games[i];
        lua_newtable(L);
        set_string(L, "where", g.where);
        set_string(L, "name", g.name);
        set_string(L, "target", g.target);
        set_int(L, "players", g.players);
        set_int(L, "max_players", g.max_players);
        set_string(L, "version", g.version);
        set_string(L, "lobby", g.lobby);
        set_bool(L, "full", g.full);
        set_bool(L, "started", g.started);
        set_bool(L, "locked", g.locked);
        set_string(L, "map", g.map);
        set_string(L, "story", g.story);
        set_int(L, "difficulty", g.difficulty);
        set_string(L, "relay", g.relay);
        set_string(L, "relay_name", g.relay_name);
        set_int(L, "ping_ms", g.ping_ms);
        lua_createtable(L, static_cast<int>(g.roster.size()), 0);
        for (std::size_t k = 0; k < g.roster.size(); ++k) {
            lua_newtable(L);
            set_string(L, "name", g.roster[k].name);
            set_string(L, "character", g.roster[k].character);
            lua_rawseti(L, -2, static_cast<lua_Integer>(k + 1));
        }
        lua_setfield(L, -2, "roster");
        lua_createtable(L, static_cast<int>(g.mods.size()), 0);
        for (std::size_t k = 0; k < g.mods.size(); ++k) {
            lua_newtable(L);
            set_string(L, "id", g.mods[k].id);
            set_string(L, "version", g.mods[k].version);
            set_bool(L, "have", g.mods[k].have);
            lua_rawseti(L, -2, static_cast<lua_Integer>(k + 1));
        }
        lua_setfield(L, -2, "mods");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_browse(lua_State* L) {
    if (Api* api = sh::coop::api()) api->browse(luaL_optstring(L, 1, "internet"), luaL_optstring(L, 2, ""));
    return 0;
}

int l_browser(lua_State* L) {
    const Api* api = sh::coop::api();
    const sh::coop::BrowserState b = api != nullptr ? api->browser() : sh::coop::BrowserState{};
    lua_newtable(L);
    set_string(L, "source", b.source);
    set_string(L, "state", b.state);
    set_string(L, "error", b.error);
    set_bool(L, "lan_ok", b.lan_ok);
    return 1;
}

int l_stop_browsing(lua_State*) {
    if (Api* api = sh::coop::api()) api->stop_browsing();
    return 0;
}

int l_relays(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<sh::coop::RelayRow> list = api != nullptr ? api->relays() : std::vector<sh::coop::RelayRow>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_string(L, "id", list[i].id);
        set_string(L, "name", list[i].name);
        set_string(L, "region", list[i].region);
        set_int(L, "load", list[i].load);
        set_int(L, "ping_ms", list[i].ping_ms);
        set_bool(L, "measuring", list[i].measuring);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_measure_relays(lua_State*) {
    if (Api* api = sh::coop::api()) api->measure_relays();
    return 0;
}

std::string field_string(lua_State* L, int t, const char* key, const char* fallback) {
    lua_getfield(L, t, key);
    const char* v = lua_isstring(L, -1) ? lua_tostring(L, -1) : fallback;
    std::string out = v != nullptr ? v : "";
    lua_pop(L, 1);
    return out;
}

// sh.coop.host_room{name, public, password, max_players, relay, story, difficulty, save}
int l_host_room(lua_State* L) {
    Api* api = sh::coop::api();
    if (api == nullptr) return no_session(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    sh::coop::HostOptions o;
    o.name = field_string(L, 1, "name", "");
    lua_getfield(L, 1, "public");
    o.listed = lua_isnil(L, -1) || lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    o.password = field_string(L, 1, "password", "");
    lua_getfield(L, 1, "max_players");
    o.max_players = lua_isinteger(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 4;
    lua_pop(L, 1);
    o.relay = field_string(L, 1, "relay", "auto");
    o.story = field_string(L, 1, "story", "");
    lua_getfield(L, 1, "difficulty");
    o.difficulty = lua_isinteger(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 0;
    lua_pop(L, 1);
    o.save = field_string(L, 1, "save", "");
    return answer(L, api->host_room(o));
}

int l_join_room(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->join_room(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""))) : no_session(L);
}

int l_join_code(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->join_code(luaL_checkstring(L, 1))) : no_session(L);
}

int l_join_address(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->join_address(luaL_checkstring(L, 1), luaL_optstring(L, 2, "")))
                          : no_session(L);
}

int l_pick_save(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->pick_save()) : no_session(L);
}

int l_picked_save(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::string s = api != nullptr ? api->picked_save() : std::string();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}

int l_clear_picked_save(lua_State*) {
    if (Api* api = sh::coop::api()) api->clear_picked_save();
    return 0;
}

int l_setting(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::string s = api != nullptr ? api->setting(luaL_checkstring(L, 1)) : std::string();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}

int l_set_setting(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->set_setting(luaL_checkstring(L, 1), luaL_checkstring(L, 2))) : no_session(L);
}

int l_nickname(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::string s = api != nullptr ? api->nickname() : std::string();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}

int l_characters(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<Api::Character> list = api != nullptr ? api->characters() : std::vector<Api::Character>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_string(L, "id", list[i].id);
        set_string(L, "label", list[i].label);
        set_bool(L, "taken", list[i].taken);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_relay(lua_State* L) {
    if (Api* api = sh::coop::api()) api->set_relay(luaL_optstring(L, 1, ""));
    return 0;
}

int l_regions(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<Api::Region> list = api != nullptr ? api->relay_regions() : std::vector<Api::Region>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_string(L, "id", list[i].id);
        set_string(L, "name", list[i].name);
        set_bool(L, "online", list[i].online);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_stories(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<Api::StoryRow> list = api != nullptr ? api->stories() : std::vector<Api::StoryRow>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_string(L, "id", list[i].id);
        set_string(L, "title", list[i].title);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_give(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->give(luaL_checkstring(L, 1), static_cast<int>(luaL_optinteger(L, 2, 1))))
                          : no_session(L);
}

int l_can_give(lua_State* L) {
    const Api* api = sh::coop::api();
    lua_pushboolean(L, api != nullptr && api->can_give(luaL_checkstring(L, 1)));
    return 1;
}

int l_clipboard(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::string text = api != nullptr ? api->clipboard() : std::string();
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int l_copy(lua_State* L) {
    if (Api* api = sh::coop::api()) api->copy(luaL_checkstring(L, 1));
    return 0;
}

int l_voices(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<Api::VoiceRow> list = api != nullptr ? api->voices() : std::vector<Api::VoiceRow>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_int(L, "index", list[i].index);
        set_string(L, "name", list[i].name);
        set_string(L, "character", list[i].character);
        set_int(L, "volume", list[i].volume);
        set_bool(L, "muted", list[i].muted);
        set_bool(L, "talking", list[i].talking);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_set_voice(lua_State* L) {
    Api* api = sh::coop::api();
    if (api == nullptr) return no_session(L);
    return answer(
        L, api->set_voice(luaL_checkstring(L, 1), static_cast<int>(luaL_checkinteger(L, 2)), lua_toboolean(L, 3) != 0));
}

int l_say(lua_State* L) {
    Api* api = sh::coop::api();
    if (api == nullptr) return no_session(L);
    return answer(L, api->say(luaL_checkstring(L, 1)));
}

int l_chat(lua_State* L) {
    const Api* api = sh::coop::api();
    const std::vector<Api::ChatRow> list = api != nullptr ? api->chat_lines() : std::vector<Api::ChatRow>{};
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_newtable(L);
        set_int(L, "player", list[i].player);
        set_string(L, "name", list[i].name);
        set_string(L, "character", list[i].character);
        set_string(L, "text", list[i].text);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_mic_level(lua_State* L) {
    Api* api = sh::coop::api();
    const Api::MicLevel m = api != nullptr ? api->mic_level() : Api::MicLevel{"off"};
    lua_newtable(L);
    set_string(L, "state", m.state);
    lua_pushnumber(L, m.level_db);
    lua_setfield(L, -2, "level_db");
    set_int(L, "threshold_db", m.threshold_db);
    set_bool(L, "open", m.open);
    return 1;
}

int l_lobby_closed(lua_State* L) {
    const Api* api = sh::coop::api();
    lua_pushboolean(L, api != nullptr && api->lobby_closed());
    return 1;
}

int l_set_lobby_closed(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->set_lobby_closed(lua_toboolean(L, 1) != 0)) : no_session(L);
}

int l_rename_room(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->rename_room(luaL_checkstring(L, 1))) : no_session(L);
}

int l_kick(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr
               ? answer(L, api->kick(static_cast<int>(luaL_checkinteger(L, 1)), lua_toboolean(L, 2) != 0))
               : no_session(L);
}

int l_unban(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->unban(luaL_checkstring(L, 1))) : no_session(L);
}

int l_clear_error(lua_State*) {
    if (Api* api = sh::coop::api()) api->clear_error();
    return 0;
}

int l_give_offer(lua_State* L) {
    const Api* api = sh::coop::api();
    const sh::coop::GiveOffer o = api != nullptr ? api->give_offer() : sh::coop::GiveOffer{};
    lua_newtable(L);
    set_string(L, "item", o.item);
    set_string(L, "label", o.label);
    set_int(L, "max", o.max);
    lua_createtable(L, static_cast<int>(o.players.size()), 0);
    for (std::size_t i = 0; i < o.players.size(); ++i) {
        lua_newtable(L);
        set_int(L, "index", o.players[i].index);
        set_string(L, "name", o.players[i].name);
        set_string(L, "character", o.players[i].character);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "players");
    return 1;
}

int l_close_give(lua_State*) {
    if (Api* api = sh::coop::api()) api->close_give();
    return 0;
}

int l_give_to(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->give_to(static_cast<int>(luaL_checkinteger(L, 1)),
                                                   static_cast<int>(luaL_optinteger(L, 2, 1))))
                          : no_session(L);
}

// The game scripts' side: whether a shared game is played, this game's player, the scene every player watches.
int l_playing(lua_State* L) {
    const Api* api = sh::coop::api();
    lua_pushboolean(L, api != nullptr && api->playing());
    return 1;
}

int l_local_player(lua_State* L) {
    const Api* api = sh::coop::api();
    lua_pushinteger(L, api != nullptr && api->playing() ? api->local_player() : 0);
    return 1;
}

int l_scene_shared(lua_State* L) {
    const Api* api = sh::coop::api();
    lua_pushboolean(L, api != nullptr && api->scene_shared());
    return 1;
}

int l_skip_scene(lua_State* L) {
    Api* api = sh::coop::api();
    return api != nullptr ? answer(L, api->skip_scene()) : no_session(L);
}

int l_set_event_play(lua_State* L) {
    Api* api = sh::coop::api();
    const std::string name = luaL_checkstring(L, 1);
    const std::string play = luaL_optstring(L, 2, "");
    return api != nullptr ? answer(L, api->set_event_play(name, play)) : no_session(L);
}

int l_set_skip_mode(lua_State* L) {
    Api* api = sh::coop::api();
    const std::string mode = luaL_checkstring(L, 1);
    return api != nullptr ? answer(L, api->set_skip_mode(mode)) : no_session(L);
}

int l_set_friendly_fire(lua_State* L) {
    Api* api = sh::coop::api();
    const bool on = lua_toboolean(L, 1) != 0;
    return api != nullptr ? answer(L, api->set_friendly_fire(on)) : no_session(L);
}

int l_set_friendly_fire_percent(lua_State* L) {
    Api* api = sh::coop::api();
    const int percent = static_cast<int>(luaL_checkinteger(L, 1));
    return api != nullptr ? answer(L, api->set_friendly_fire_percent(percent)) : no_session(L);
}

int l_set_monster_health(lua_State* L) {
    Api* api = sh::coop::api();
    const int percent = static_cast<int>(luaL_checkinteger(L, 1));
    return api != nullptr ? answer(L, api->set_monster_health(percent)) : no_session(L);
}

int l_set_revive_health(lua_State* L) {
    Api* api = sh::coop::api();
    const int percent = static_cast<int>(luaL_checkinteger(L, 1));
    return api != nullptr ? answer(L, api->set_revive_health(percent)) : no_session(L);
}

// A radius in metres as the game's Q12 (truncated, as Q12() is).
std::int32_t radius_arg(lua_State* L, int arg) {
    const lua_Number metres = luaL_checknumber(L, arg);
    if (!(metres >= 0.0) || metres > 100000.0) luaL_argerror(L, arg, "a radius of 0 to 100000 metres");
    return static_cast<std::int32_t>(metres * 4096.0);
}

int l_all_players_near(lua_State* L) {
    const std::int32_t radius = radius_arg(L, 1);
    const Api* api = sh::coop::api();
    lua_pushboolean(L, api == nullptr || !api->playing() || api->all_players_near(radius));
    return 1;
}

int l_partners_long_gun_ammo(lua_State* L) {
    const Api* api = sh::coop::api();
    lua_pushinteger(L, api != nullptr && api->playing() ? api->partners_long_gun_ammo() : 0);
    return 1;
}

int l_gather(lua_State* L) {
    const std::int32_t radius = radius_arg(L, 1);
    const std::string message = luaL_optstring(L, 2, "");
    Api* api = sh::coop::api();
    lua_pushboolean(L, api == nullptr || !api->playing() || api->gather(radius, message));
    return 1;
}

}  // namespace

void open_coop_api(lua_State* L) {
    static const luaL_Reg fns[] = {{"status", l_status},         {"active", l_active},     {"host", l_host},
                                   {"join", l_join},             {"leave", l_leave},       {"ready", l_ready},
                                   {"character", l_character},   {"difficulty", l_difficulty},
                                   {"story", l_story},           {"cheats", l_cheats},     {"start", l_start},
                                   {"search", l_search},         {"games", l_games},       {"characters", l_characters},
                                   {"relay", l_relay},           {"regions", l_regions},   {"stories", l_stories},
                                   {"give", l_give},             {"download_mods", l_download_mods},
                                   {"can_give", l_can_give},     {"clipboard", l_clipboard}, {"copy", l_copy},
                                   {"saves", l_saves},           {"start_save", l_start_save},
                                   {"continue_game", l_continue_game},
                                   {"browse", l_browse},         {"browser", l_browser},
                                   {"stop_browsing", l_stop_browsing}, {"relays", l_relays},
                                   {"measure_relays", l_measure_relays}, {"host_room", l_host_room},
                                   {"join_room", l_join_room},   {"join_code", l_join_code},
                                   {"join_address", l_join_address}, {"pick_save", l_pick_save},
                                   {"picked_save", l_picked_save}, {"clear_picked_save", l_clear_picked_save},
                                   {"nickname", l_nickname},     {"setting", l_setting},
                                   {"set_setting", l_set_setting},
                                   {"voices", l_voices},         {"set_voice", l_set_voice},
                                   {"say", l_say},               {"chat", l_chat},
                                   {"mic_level", l_mic_level},
                                   {"lobby_closed", l_lobby_closed}, {"set_lobby_closed", l_set_lobby_closed},
                                   {"playing", l_playing},       {"local_player", l_local_player},
                                   {"scene_shared", l_scene_shared}, {"skip_scene", l_skip_scene},
                                   {"set_event_play", l_set_event_play},
                                   {"set_skip_mode", l_set_skip_mode}, {"set_friendly_fire", l_set_friendly_fire},
                                   {"set_friendly_fire_percent", l_set_friendly_fire_percent},
                                   {"set_monster_health", l_set_monster_health},
                                   {"set_revive_health", l_set_revive_health},
                                   {"all_players_near", l_all_players_near}, {"gather", l_gather},
                                   {"partners_long_gun_ammo", l_partners_long_gun_ammo},
                                   {"rename_room", l_rename_room}, {"kick", l_kick},
                                   {"unban", l_unban},           {"clear_error", l_clear_error},
                                   {"give_offer", l_give_offer}, {"give_to", l_give_to},
                                   {"close_give", l_close_give},
                                   {nullptr, nullptr}};
    luaL_newlib(L, fns);
    lua_setfield(L, -2, "coop");
}

}  // namespace sh::script
