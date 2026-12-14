// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The saved map variables of a shared game (engine/scripting/saved_map_vars.h) as the partners last heard of them:
// what changed here goes out with the flags (net::Flags::map_vars), what a partner sent is written in. The host's
// value is the truth: he sends a joiner's change on to everyone, the joiner too.

#pragma once

#include <cstdint>
#include <vector>

#include "net/protocol/messages.h"

namespace sh::features::coop {

class MapVarSync {
public:
    // The elements whose values changed here since the last look. The first look only notes them (a joiner takes the
    // host's values whole with his flags).
    std::vector<sh::net::MapVarChange> news();
    // A partner's values written in; returns those this game knows (a host sends them to everyone).
    std::vector<sh::net::MapVarChange> take(const std::vector<sh::net::MapVarChange>& vars);
    // Whether a value changed here that news() has not told yet (a difference of the sums that is no divergence).
    bool pending() const;
    // Every element as it is now (the host's whole set for a joiner).
    static std::vector<sh::net::MapVarChange> all();
    void clear() { known_.clear(); }

private:
    std::vector<std::vector<std::int64_t>> known_;
};

}  // namespace sh::features::coop
