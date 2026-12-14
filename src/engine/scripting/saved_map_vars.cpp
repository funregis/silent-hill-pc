// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/scripting/saved_map_vars.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>

#include "engine/log/sh_log.h"
#include "engine/maps/map_runtime.h"
#include "engine/mods/data_reload.h"
#include "engine/vfs/vfs_data_json.h"
#include "formats/common/json.h"

extern "C" {
const char* ShGameData_Path(void);
}

namespace sh::scripting {

namespace {

bool number_type(std::string_view s, MapVarType* t) {
    static constexpr struct {
        std::string_view name;
        MapVarType type;
    } kTypes[] = {{"s8", MapVarType::S8},   {"u8", MapVarType::U8},   {"s16", MapVarType::S16},
                  {"u16", MapVarType::U16}, {"s32", MapVarType::S32}, {"u32", MapVarType::U32}};
    for (const auto& k : kTypes) {
        if (s == k.name) {
            *t = k.type;
            return true;
        }
    }
    return false;
}

struct Registry {
    std::vector<SavedMapVar> vars;
    std::uint32_t epoch = sh::mods::kNeverRead;
    bool fixed = false;  // set by a test: the data is not read
};

Registry& registry() {
    static Registry r;
    return r;
}

void read_into(const std::string& path, std::vector<SavedMapVar>& out, std::set<std::string>& seen) {
    const std::optional<std::string> text = ShVfs_ReadDataJsonText(path.c_str(), ShGameData_Path());
    if (!text) return;
    std::vector<std::string> errors;
    for (SavedMapVar& v : parse_saved_map_vars(*text, path, errors)) {
        if (!seen.insert(v.name).second) {
            errors.push_back(path + ": saved storage '" + v.name + "' is declared saved twice; the first one counts");
            continue;
        }
        out.push_back(std::move(v));
    }
    for (const std::string& e : errors) SH_LOG_WARN(GAME, "[SCRIPT] %s", e.c_str());
}

void* element_address(const SavedMapVar& v, int element) {
    const std::size_t bytes = v.offset + v.stride * static_cast<std::size_t>(v.count);
    char* base = static_cast<char*>(sh::maps::map_variables().block(v.name, bytes));
    return base != nullptr ? base + v.offset + v.stride * static_cast<std::size_t>(element) : nullptr;
}

std::int64_t read_value(const void* p, MapVarType t) {
    switch (t) {
        case MapVarType::S8:
            return *static_cast<const std::int8_t*>(p);
        case MapVarType::U8:
            return *static_cast<const std::uint8_t*>(p);
        case MapVarType::S16:
            return *static_cast<const std::int16_t*>(p);
        case MapVarType::U16:
            return *static_cast<const std::uint16_t*>(p);
        case MapVarType::S32:
            return *static_cast<const std::int32_t*>(p);
        case MapVarType::U32:
            return *static_cast<const std::uint32_t*>(p);
        case MapVarType::Ref:
            break;
    }
    return 0;
}

void write_value(void* p, MapVarType t, std::int64_t v) {
    switch (t) {
        case MapVarType::S8:
            *static_cast<std::int8_t*>(p) = static_cast<std::int8_t>(v);
            break;
        case MapVarType::U8:
            *static_cast<std::uint8_t*>(p) = static_cast<std::uint8_t>(v);
            break;
        case MapVarType::S16:
            *static_cast<std::int16_t*>(p) = static_cast<std::int16_t>(v);
            break;
        case MapVarType::U16:
            *static_cast<std::uint16_t*>(p) = static_cast<std::uint16_t>(v);
            break;
        case MapVarType::S32:
            *static_cast<std::int32_t*>(p) = static_cast<std::int32_t>(v);
            break;
        case MapVarType::U32:
            *static_cast<std::uint32_t*>(p) = static_cast<std::uint32_t>(v);
            break;
        case MapVarType::Ref:
            break;
    }
}

}  // namespace

std::vector<SavedMapVar> parse_saved_map_vars(std::string_view text, const std::string& file,
                                              std::vector<std::string>& errors) {
    std::vector<SavedMapVar> out;
    auto doc = sh::json::parse(std::string(text));
    if (!doc) return out;  // map_vars.cpp reports a file that does not parse
    const sh::json::Value* vars = doc.value().find("vars");
    if (vars == nullptr || vars->type() != sh::json::Value::Type::Object) return out;
    for (const auto& [name, v] : vars->members()) {
        const sh::json::Value* saved = v.find("saved");
        if (saved == nullptr || !saved->is_bool() || !saved->boolean()) continue;
        const sh::json::Value* storage = v.find("storage");
        const sh::json::Value* type = v.find("type");
        const auto text_of = [](const sh::json::Value* m) {
            return m != nullptr && m->type() == sh::json::Value::Type::String ? m->string() : std::string();
        };
        const auto int_of = [&](const char* key, long long fallback) {
            const sh::json::Value* m = v.find(key);
            return m != nullptr && m->is_integer() ? static_cast<long long>(m->integer()) : fallback;
        };
        SavedMapVar s;
        s.name = text_of(storage);
        const std::string type_name = type != nullptr ? text_of(type) : "s32";
        std::string why;
        if (v.find("symbol") != nullptr || v.find("object") != nullptr || s.name.empty()) {
            why = "only a \"storage\" variable can be saved (a symbol's or an object's value belongs to the map)";
        } else if (v.find("layout") != nullptr || !number_type(type_name, &s.type)) {
            why = "only a number type (s8 u8 s16 u16 s32 u32) can be saved";
        }
        s.count = static_cast<int>(int_of("count", 1));
        s.offset = static_cast<std::size_t>(std::max(0LL, int_of("offset", 0)));
        if (why.empty()) {
            s.stride = static_cast<std::size_t>(std::max(1LL, int_of("stride", map_var_type_size(s.type))));
            if (s.count < 1 || s.count > 4096) why = "its \"count\" must be 1 to 4096";
        }
        if (const sh::json::Value* d = v.find("default"); why.empty() && d != nullptr) {
            if (!d->is_integer()) {
                why = "its \"default\" must be a whole number";
            } else {
                s.initial = d->integer();
            }
        }
        if (!why.empty()) {
            errors.push_back(file + ": variable '" + name + "' cannot be saved: " + why);
            continue;
        }
        out.push_back(std::move(s));
    }
    return out;
}

const std::vector<SavedMapVar>& saved_map_vars() {
    Registry& r = registry();
    if (r.fixed || !sh::mods::data_stale(r.epoch)) return r.vars;
    std::vector<SavedMapVar> vars;
    std::set<std::string> seen;
    read_into("config/map_vars.json", vars, seen);
    std::vector<std::string> maps;
    std::error_code ec;
    if (const char* root = ShGameData_Path(); root != nullptr) {
        for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(root) / "maps", ec)) {
            if (e.is_directory(ec)) maps.push_back(e.path().filename().string());
        }
    }
    std::sort(maps.begin(), maps.end());
    for (const std::string& m : maps) read_into("maps/" + m + "/map_vars.json", vars, seen);
    std::sort(vars.begin(), vars.end(), [](const SavedMapVar& a, const SavedMapVar& b) { return a.name < b.name; });
    r.vars = std::move(vars);
    return r.vars;
}

void set_saved_map_vars_for_test(std::vector<SavedMapVar> vars, bool use_data) {
    Registry& r = registry();
    std::sort(vars.begin(), vars.end(), [](const SavedMapVar& a, const SavedMapVar& b) { return a.name < b.name; });
    r.vars = std::move(vars);
    r.fixed = !use_data;
    r.epoch = sh::mods::kNeverRead;
}

int saved_map_var_index(std::string_view name) {
    const std::vector<SavedMapVar>& vars = saved_map_vars();
    const auto it = std::lower_bound(vars.begin(), vars.end(), name,
                                     [](const SavedMapVar& v, std::string_view n) { return v.name < n; });
    return it != vars.end() && it->name == name ? static_cast<int>(it - vars.begin()) : -1;
}

std::vector<std::int64_t> saved_map_var_values(std::size_t index) {
    std::vector<std::int64_t> out;
    const std::vector<SavedMapVar>& vars = saved_map_vars();
    if (index >= vars.size()) return out;
    const SavedMapVar& v = vars[index];
    for (int e = 0; e < v.count; ++e) {
        const void* p = element_address(v, e);
        out.push_back(p != nullptr ? read_value(p, v.type) : 0);
    }
    return out;
}

bool set_saved_map_var(std::size_t index, int element, std::int64_t value) {
    const std::vector<SavedMapVar>& vars = saved_map_vars();
    if (index >= vars.size() || element < 0 || element >= vars[index].count) return false;
    void* p = element_address(vars[index], element);
    if (p == nullptr) return false;
    write_value(p, vars[index].type, value);
    return true;
}

void reset_saved_map_vars() {
    const std::vector<SavedMapVar>& vars = saved_map_vars();
    for (std::size_t i = 0; i < vars.size(); ++i) {
        for (int e = 0; e < vars[i].count; ++e) set_saved_map_var(i, e, vars[i].initial);
    }
}

SavedMapVarValues saved_map_vars_snapshot() {
    SavedMapVarValues out;
    const std::vector<SavedMapVar>& vars = saved_map_vars();
    for (std::size_t i = 0; i < vars.size(); ++i) out.emplace_back(vars[i].name, saved_map_var_values(i));
    return out;
}

void restore_saved_map_vars(const SavedMapVarValues& saved, std::vector<std::string>* dropped) {
    reset_saved_map_vars();
    for (const auto& [name, values] : saved) {
        const int i = saved_map_var_index(name);
        if (i < 0) {
            if (dropped != nullptr) dropped->push_back(name);
            continue;
        }
        const int n =
            std::min<int>(static_cast<int>(values.size()), saved_map_vars()[static_cast<std::size_t>(i)].count);
        for (int e = 0; e < n; ++e)
            set_saved_map_var(static_cast<std::size_t>(i), e, values[static_cast<std::size_t>(e)]);
    }
}

}  // namespace sh::scripting
