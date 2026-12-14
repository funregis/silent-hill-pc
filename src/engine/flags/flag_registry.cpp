// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/flags/flag_registry.h"

#include "engine/ids/ids.h"
#include "engine/mods/mods.h"
#include "formats/common/json.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>

namespace sh::flags {

namespace fs = std::filesystem;

namespace {

Result<std::string> read_file(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return Result<std::string>::fail("cannot read " + file.string());
    }
    return Result<std::string>::ok(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
}

// The flag declaration files of a directory: flags/*.json by name, and flags.json unless `only_dir`.
std::vector<fs::path> declaration_files(const fs::path& dir, bool only_dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (!only_dir && fs::is_regular_file(dir / "flags.json", ec)) {
        out.push_back(dir / "flags.json");
    }
    std::vector<fs::path> listed;
    if (fs::is_directory(dir / "flags", ec)) {
        for (const fs::directory_entry& e : fs::directory_iterator(dir / "flags", ec)) {
            if (e.path().extension() == ".json" && e.is_regular_file(ec)) {
                listed.push_back(e.path());
            }
        }
    }
    std::sort(listed.begin(), listed.end());
    out.insert(out.end(), listed.begin(), listed.end());
    return out;
}

}  // namespace

const FlagInfo* FlagRegistry::find(std::string_view id) const {
    const auto it = index_.find(id);
    return it != index_.end() ? &flags_[it->second] : nullptr;
}

Result<int> FlagRegistry::apply(std::string_view text, std::string_view ns, std::string_view origin,
                                std::vector<std::string>& warnings) {
    auto doc = json::parse(text);
    if (!doc) {
        return Result<int>::fail(std::string(origin) + ": " + doc.error());
    }
    const json::Value* list = doc.value().find("flags");
    if (list == nullptr || !list->is_object()) {
        return Result<int>::fail(std::string(origin) + ": no \"flags\" object");
    }
    const bool base = ns == ids::kBaseNamespace;
    const json::Value* kind = doc.value().find("kind");
    const bool marks = kind != nullptr && kind->is_string() && kind->string() == "paper_map_mark";
    // Former names in "aliases" / "old_save_names": short ones are of this file's namespace.
    const auto former = [&](const json::Value& entry, const char* key, const std::string& id,
                            std::vector<std::string>& out) {
        const json::Value* list = entry.find(key);
        if (list == nullptr || !list->is_array()) {
            return;
        }
        for (const json::Value& a : list->array()) {
            const bool ok = a.is_string() && (a.string().find(':') != std::string::npos ? ids::valid_id(a.string())
                                                                                          : ids::valid_local_name(a.string()));
            if (!ok) {
                warnings.push_back(std::string(origin) + ": " + id + ": a " + key + " entry is not a flag name");
                continue;
            }
            out.push_back(a.string().find(':') != std::string::npos ? a.string() : ids::qualify(a.string(), ns));
        }
    };
    int count = 0;
    for (const auto& [name, entry] : list->members()) {
        std::string id;
        if (name.find(':') != std::string::npos) {
            if (!ids::valid_id(name)) {
                warnings.push_back(std::string(origin) + ": '" + name + "' is not a flag name");
                continue;
            }
            id = name;
            if (ids::namespace_of(id) != ns && find(id) == nullptr) {
                warnings.push_back(std::string(origin) + ": " + id + " is another namespace's flag that nothing declares");
                continue;
            }
        } else {
            if (!ids::valid_local_name(name)) {
                warnings.push_back(std::string(origin) + ": '" + name + "' is not a flag name");
                continue;
            }
            // A mod's short name of a base flag is that flag (a patch of its description).
            const std::string base_id = ids::qualify(name);
            id = (!base && find(base_id) != nullptr) ? base_id : ids::qualify(name, ns);
        }
        std::string description;
        if (const json::Value* d = entry.find("description"); d != nullptr && d->is_string()) {
            description = d->string();
        }
        FlagInfo* info = nullptr;
        if (const auto it = index_.find(id); it != index_.end()) {
            info = &flags_[it->second];
            if (!description.empty()) {
                info->description = description;
            }
        } else {
            index_.emplace(id, flags_.size());
            flags_.push_back({id, description, std::string(origin), {}, {}, false});
            info = &flags_.back();
        }
        former(entry, "aliases", id, info->aliases);
        former(entry, "old_save_names", id, info->old_save_names);
        info->paper_map_mark = info->paper_map_mark || marks;
        ++count;
    }
    return Result<int>::ok(count);
}

std::string weather_zone_flags(std::string_view zones_json, std::string_view mod_id) {
    const auto doc = json::parse(zones_json);
    const json::Value* zones = doc ? doc.value().find("zones") : nullptr;
    if (zones == nullptr || !zones->is_array()) return {};
    std::string out;
    for (const json::Value& zone : zones->array()) {
        const json::Value* id = zone.find("id");
        if (id == nullptr || !id->is_string() || ids::namespace_of(ids::qualify(id->string(), mod_id)) != mod_id) {
            continue;  // another mod's zone patched here: its flags are that mod's
        }
        const std::string name(ids::local_name(id->string()));
        if (!ids::valid_local_name(name)) continue;
        for (const char* state : {"off", "on", "none", "snow", "rain", "weather"}) {
            out += out.empty() ? "{\"flags\": {" : ", ";
            out += "\"weather_" + name + "_" + state + "\": {\"description\": \"The weather zone " + name +
                   (state[0] == 'o' ? std::string(" is switched ") + state
                                    : std::string(" has the kind ") + state + " instead of its file's") +
                   " (sh.weather.zone_set_" + (state[0] == 'o' ? "enabled" : "kind") + ").\"}";
        }
    }
    return out.empty() ? out : out + "}}";
}

Result<FlagRegistry> FlagRegistry::load(const fs::path& gamedata_dir, const fs::path& mods_dir,
                                        std::vector<std::string>& warnings) {
    FlagRegistry registry;
    std::error_code ec;
    // A base without flags/ is an older gamedata layout: one flags.json. A stale flags.json next to
    // flags/ (an older copy in a build directory) is ignored.
    const std::vector<fs::path> base_files = declaration_files(gamedata_dir, fs::is_directory(gamedata_dir / "flags", ec));
    for (const fs::path& base : base_files) {
        auto text = read_file(base);
        if (!text) {
            return Result<FlagRegistry>::fail(text.error());
        }
        auto applied = registry.apply(text.value(), ids::kBaseNamespace, base.string(), warnings);
        if (!applied) {
            return Result<FlagRegistry>::fail(applied.error());
        }
    }
    if (!mods::folder_in_use(mods_dir)) {
        return Result<FlagRegistry>::ok(std::move(registry));
    }
    std::vector<std::string> mod_warnings;
    for (const mods::ModInfo& mod : mods::discover(mods_dir, mod_warnings)) {
        for (const fs::path& file : declaration_files(mod.root, false)) {
            auto text = read_file(file);
            // A broken mod file costs that mod its flags, not the game its start.
            auto applied = text ? registry.apply(text.value(), mod.id, file.string(), warnings)
                                : Result<int>::fail(text.error());
            if (!applied) {
                warnings.push_back(applied.error());
            }
        }
    }
    // The state of a mod's weather zones is event flags the zone files declare by being there
    // (engine/world/weather_zones.h, zone_flag).
    for (const mods::ModInfo& mod : mods::discover(mods_dir, mod_warnings)) {
        std::vector<fs::path> files;
        for (fs::directory_iterator it(mod.root / "maps", ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path file = it->path() / "weather_zones.json";
            if (fs::is_regular_file(file, ec)) files.push_back(file);
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            const auto text = read_file(file);
            const std::string declared = text ? weather_zone_flags(text.value(), mod.id) : std::string();
            if (declared.empty()) continue;
            auto applied = registry.apply(declared, mod.id, file.string(), warnings);
            if (!applied) warnings.push_back(applied.error());
        }
    }
    for (const std::string& w : mod_warnings) {
        warnings.push_back("mods: " + w);
    }
    return Result<FlagRegistry>::ok(std::move(registry));
}

std::map<std::string, int, std::less<>> FlagRegistry::assign_bits(const std::map<std::string, int, std::less<>>& base_bits,
                                                                  int bit_count, std::vector<std::string>& warnings) const {
    std::map<std::string, int, std::less<>> out(base_bits.begin(), base_bits.end());
    std::set<int> taken;
    for (const auto& [id, bit] : base_bits) {
        taken.insert(bit);
    }
    // New flags in a fixed order (namespace, then name): the same mods give the same bits,
    // whatever order their files were read in.
    std::vector<const FlagInfo*> fresh;
    for (const FlagInfo& f : flags_) {
        if (out.find(f.id) == out.end()) {
            fresh.push_back(&f);  // a mod's flag, or a base flag the original layout does not have
        }
    }
    std::sort(fresh.begin(), fresh.end(), [](const FlagInfo* a, const FlagInfo* b) { return a->id < b->id; });
    // The base game's own flags first take the free bits of the layout, from the top down, as they always did: a mod
    // never moves them. A mod's flags, and base flags the layout has no room for, are numbered from bit_count up,
    // as many as there are (the run-time store grows; saves name them).
    int next = bit_count - 1;
    int beyond = bit_count;
    for (const bool mods : {false, true}) {
        for (const FlagInfo* f : fresh) {
            if (ids::is_base(f->id) == mods) {
                continue;
            }
            while (!mods && next > 0 && taken.count(next) != 0) {
                --next;
            }
            if (mods || next <= 0) {
                while (taken.count(beyond) != 0) {
                    ++beyond;  // a number handed out before (a data reload keeps it)
                }
                out.emplace(f->id, beyond);
                taken.insert(beyond++);
                continue;
            }
            out.emplace(f->id, next);
            taken.insert(next);
        }
    }
    (void)warnings;
    return out;
}

std::vector<std::string> set_flag_names(std::span<const std::uint32_t> words, FlagNameOf name_of) {
    std::vector<std::string> out;
    const int bits = static_cast<int>(words.size() * 32);
    for (int bit = 1; bit < bits && name_of != nullptr; ++bit) {
        if (((words[static_cast<std::size_t>(bit >> 5)] >> (bit & 31)) & 1u) == 0) {
            continue;
        }
        if (const char* name = name_of(bit)) {
            out.emplace_back(name);
        }
    }
    return out;
}

bool apply_flag_names(std::span<std::uint32_t> words, const std::vector<std::string>& names, FlagNumberOf number_of,
                      FlagNameOf name_of, std::vector<std::string>& unknown) {
    if (number_of == nullptr || name_of == nullptr) {
        return false;
    }
    const int bits = static_cast<int>(words.size() * 32);
    std::vector<std::uint32_t> listed(words.size(), 0);
    for (const std::string& name : names) {
        const int bit = number_of(name.c_str());
        if (bit <= 0 || bit >= bits) {
            unknown.push_back(name);
            continue;
        }
        listed[static_cast<std::size_t>(bit >> 5)] |= 1u << (bit & 31);
    }
    bool changed = false;
    for (int bit = 1; bit < bits; ++bit) {
        if (name_of(bit) == nullptr) {
            continue;
        }
        const std::size_t w = static_cast<std::size_t>(bit >> 5);
        const std::uint32_t mask = 1u << (bit & 31);
        if ((words[w] & mask) != (listed[w] & mask)) {
            words[w] = (words[w] & ~mask) | (listed[w] & mask);
            changed = true;
        }
    }
    return changed;
}

}  // namespace sh::flags
