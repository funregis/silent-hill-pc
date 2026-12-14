// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// Map variables that are part of the save: a "storage" variable of a number type declared with "saved": true in
// config/map_vars.json or any maps/<map>/map_vars.json (each patched by the active mods):
//
//     {"vars": {"zone_state": {"storage": "mymod:zone_state", "type": "u8", "count": 4, "saved": true, "default": 0}}}
//
// Its name in the save is its storage key, which is global: the value stays when the player leaves the map and comes
// back, while sh.map.get/set reach it only where it is declared. The base game's keys are "<map>/<name>"; a mod's
// start with its id and a colon. A new game sets every element to "default" (0 when absent). In a shared game the
// host's values are the truth (features/coop).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/scripting/map_vars.h"

namespace sh::scripting {

struct SavedMapVar {
    std::string name;  // the storage key
    MapVarType type = MapVarType::S32;
    std::size_t offset = 0;
    std::size_t stride = 4;
    int count = 1;
    std::int64_t initial = 0;  // "default"
};

using SavedMapVarValues = std::vector<std::pair<std::string, std::vector<std::int64_t>>>;

// The saved variables one map_vars.json text declares (`file` names it in the messages); a "saved" the rules refuse
// is reported in `errors` and the variable stays an unsaved one.
std::vector<SavedMapVar> parse_saved_map_vars(std::string_view text, const std::string& file,
                                              std::vector<std::string>& errors);

// Every saved variable of the game data and the active mods, sorted by name (the order is the same in every game with
// the same data: the multiplayer refers to them by their place in it).
const std::vector<SavedMapVar>& saved_map_vars();
// Replaces the list (tests); an empty list with `use_data` true reads the data again on the next call.
void set_saved_map_vars_for_test(std::vector<SavedMapVar> vars, bool use_data);

int saved_map_var_index(std::string_view name);  // -1 for none
std::vector<std::int64_t> saved_map_var_values(std::size_t index);
// Writes one element (as its type keeps it); false when the index or the element is out of range.
bool set_saved_map_var(std::size_t index, int element, std::int64_t value);

// A new game: every element at its default.
void reset_saved_map_vars();
// What a save keeps, and a loaded save's values back (a variable the save lacks gets its default; a name nobody
// declares any more is left out and named in `dropped`).
SavedMapVarValues saved_map_vars_snapshot();
void restore_saved_map_vars(const SavedMapVarValues& saved, std::vector<std::string>* dropped);

}  // namespace sh::scripting
