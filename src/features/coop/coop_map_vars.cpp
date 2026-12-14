// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "features/coop/coop_map_vars.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "engine/scripting/saved_map_vars.h"

namespace sh::features::coop {

namespace {

// Flags::map_vars numbers a variable with 16 bits.
constexpr std::size_t kMaxVars = 0x10000;

std::size_t var_count() { return std::min(sh::scripting::saved_map_vars().size(), kMaxVars); }

}  // namespace

std::vector<sh::net::MapVarChange> MapVarSync::news() {
    std::vector<sh::net::MapVarChange> out;
    const std::size_t vars = var_count();
    const bool first = known_.size() != vars;
    known_.resize(vars);
    for (std::size_t i = 0; i < vars; ++i) {
        std::vector<std::int64_t> now = sh::scripting::saved_map_var_values(i);
        const std::vector<std::int64_t>& known = known_[i];
        for (std::size_t e = 0; !first && e < now.size(); ++e) {
            if (e < known.size() && known[e] == now[e]) continue;
            out.push_back(
                {static_cast<std::uint16_t>(i), static_cast<std::uint16_t>(e), static_cast<std::int32_t>(now[e])});
        }
        known_[i] = std::move(now);
    }
    return out;
}

std::vector<sh::net::MapVarChange> MapVarSync::take(const std::vector<sh::net::MapVarChange>& vars) {
    std::vector<sh::net::MapVarChange> taken;
    for (const sh::net::MapVarChange& v : vars) {
        if (sh::scripting::set_saved_map_var(v.var, v.element, v.value)) taken.push_back(v);
    }
    // Known as written (as its type keeps it), so this game does not tell the partners again.
    const std::size_t count = var_count();
    if (known_.size() != count) {
        news();
        return taken;
    }
    for (const sh::net::MapVarChange& v : taken) known_[v.var] = sh::scripting::saved_map_var_values(v.var);
    return taken;
}

bool MapVarSync::pending() const {
    if (known_.size() != var_count()) return false;
    for (std::size_t i = 0; i < known_.size(); ++i) {
        if (sh::scripting::saved_map_var_values(i) != known_[i]) return true;
    }
    return false;
}

std::vector<sh::net::MapVarChange> MapVarSync::all() {
    std::vector<sh::net::MapVarChange> out;
    for (std::size_t i = 0; i < var_count(); ++i) {
        const std::vector<std::int64_t> values = sh::scripting::saved_map_var_values(i);
        for (std::size_t e = 0; e < values.size(); ++e) {
            out.push_back(
                {static_cast<std::uint16_t>(i), static_cast<std::uint16_t>(e), static_cast<std::int32_t>(values[e])});
        }
    }
    return out;
}

}  // namespace sh::features::coop
