// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map variables that are part of the save (src/engine/scripting/saved_map_vars.h): what "saved" accepts and
// refuses, the defaults of a new game, the values a save keeps and gives back, a name nobody declares any more.
#include "engine/scripting/saved_map_vars.h"
#include "framework/sh_test.h"

#include <string>
#include <vector>

namespace sm = sh::scripting;

namespace {

bool has(const std::vector<std::string>& errors, const std::string& part) {
    for (const std::string& e : errors) {
        if (e.find(part) != std::string::npos) return true;
    }
    return false;
}

}  // namespace

SH_TEST(saved_map_vars_declare_and_refuse) {
    const char* text = R"({"vars": {
        "plain": {"storage": "test:plain", "type": "u8"},
        "zones": {"storage": "test:zones", "type": "u8", "count": 4, "saved": true, "default": 2},
        "score": {"storage": "test:score", "saved": true},
        "off": {"storage": "test:off", "type": "s16", "saved": false},
        "sym": {"symbol": "D_SOMETHING", "type": "u8", "saved": true},
        "obj": {"object": "thing", "saved": true},
        "ref": {"storage": "test:ref", "type": "ref", "saved": true},
        "lay": {"storage": "test:lay", "layout": "x", "saved": true},
        "many": {"storage": "test:many", "type": "u8", "count": 5000, "saved": true},
        "half": {"storage": "test:half", "type": "u8", "saved": true, "default": 1.5}
    }})";
    std::vector<std::string> errors;
    const std::vector<sm::SavedMapVar> vars = sm::parse_saved_map_vars(text, "maps/test/map_vars.json", errors);
    SH_CHECK(vars.size() == 2);
    bool zones = false, score = false;
    for (const sm::SavedMapVar& v : vars) {
        if (v.name == "test:zones") {
            zones = v.type == sm::MapVarType::U8 && v.count == 4 && v.stride == 1 && v.initial == 2;
        }
        if (v.name == "test:score") score = v.type == sm::MapVarType::S32 && v.count == 1 && v.initial == 0;
    }
    SH_CHECK(zones && score);
    SH_CHECK(errors.size() == 6);
    SH_CHECK(has(errors, "maps/test/map_vars.json: variable 'sym' cannot be saved: only a \"storage\" variable"));
    SH_CHECK(has(errors, "variable 'obj' cannot be saved: only a \"storage\" variable"));
    SH_CHECK(has(errors, "variable 'ref' cannot be saved: only a number type"));
    SH_CHECK(has(errors, "variable 'lay' cannot be saved: only a number type"));
    SH_CHECK(has(errors, "variable 'many' cannot be saved: its \"count\""));
    SH_CHECK(has(errors, "variable 'half' cannot be saved: its \"default\""));
}

SH_TEST(saved_map_vars_new_game_save_and_load) {
    sm::SavedMapVar zones{"test:sv_zones", sm::MapVarType::U8, 0, 1, 4, 2};
    sm::SavedMapVar score{"test:sv_score", sm::MapVarType::S16, 0, 2, 1, -1};
    sm::set_saved_map_vars_for_test({zones, score}, false);
    SH_CHECK(sm::saved_map_vars().size() == 2 && sm::saved_map_vars()[0].name == "test:sv_score");
    SH_CHECK(sm::saved_map_var_index("test:sv_zones") == 1 && sm::saved_map_var_index("test:none") == -1);
    // A new game: every element at its default.
    sm::reset_saved_map_vars();
    SH_CHECK((sm::saved_map_var_values(1) == std::vector<std::int64_t>{2, 2, 2, 2}));
    SH_CHECK((sm::saved_map_var_values(0) == std::vector<std::int64_t>{-1}));
    // Values as their type keeps them; an element past the count is refused.
    SH_CHECK(sm::set_saved_map_var(1, 3, 300));
    SH_CHECK(sm::saved_map_var_values(1)[3] == 44);
    SH_CHECK(!sm::set_saved_map_var(1, 4, 1) && !sm::set_saved_map_var(2, 0, 1));
    SH_CHECK(sm::set_saved_map_var(0, 0, 1234));
    const sm::SavedMapVarValues saved = sm::saved_map_vars_snapshot();
    SH_CHECK(saved.size() == 2 && saved[0].first == "test:sv_score" &&
             saved[0].second == std::vector<std::int64_t>{1234});
    // Loading: the save's values back; a variable the save lacks gets its default; a name declared nowhere is dropped.
    sm::reset_saved_map_vars();
    std::vector<std::string> dropped;
    sm::restore_saved_map_vars(saved, &dropped);
    SH_CHECK(dropped.empty());
    SH_CHECK((sm::saved_map_var_values(1) == std::vector<std::int64_t>{2, 2, 2, 44}));
    SH_CHECK((sm::saved_map_var_values(0) == std::vector<std::int64_t>{1234}));
    sm::restore_saved_map_vars({{"gone:thing", {5}}, {"test:sv_zones", {7}}}, &dropped);
    SH_CHECK((dropped == std::vector<std::string>{"gone:thing"}));
    SH_CHECK((sm::saved_map_var_values(1) == std::vector<std::int64_t>{7, 2, 2, 2}));
    SH_CHECK((sm::saved_map_var_values(0) == std::vector<std::int64_t>{-1}));
    sm::set_saved_map_vars_for_test({}, true);
}
