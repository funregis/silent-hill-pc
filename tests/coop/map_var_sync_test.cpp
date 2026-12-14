// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The saved map variables of a shared game (src/features/coop/coop_map_vars.h) over the wire: a host's change reaches
// a joiner, a joiner's change goes to the host, who sends it to everyone, and nobody tells it again. The two games
// share one process here, so each side's values are put in place before its turn.
#include "engine/scripting/saved_map_vars.h"
#include "features/coop/coop_map_vars.h"
#include "framework/sh_test.h"
#include "net/protocol/messages.h"

#include <vector>

namespace sm = sh::scripting;
namespace net = sh::net;
using sh::features::coop::MapVarSync;

namespace {

std::vector<net::MapVarChange> over_the_wire(const std::vector<net::MapVarChange>& vars) {
    net::Flags f;
    f.map_vars = vars;
    net::Message m;
    m.body = f;
    auto back = net::decode(net::encode(m));
    return back ? std::get<net::Flags>(back.value().body).map_vars : std::vector<net::MapVarChange>{};
}

}  // namespace

SH_TEST(map_var_sync_host_to_joiner_and_back) {
    sm::set_saved_map_vars_for_test(
        {{"test:sync_a", sm::MapVarType::U8, 0, 1, 3, 0}, {"test:sync_b", sm::MapVarType::S32, 0, 4, 1, 0}}, false);
    sm::reset_saved_map_vars();
    MapVarSync host, joiner;
    // The first look notes; nothing changed since.
    SH_CHECK(host.news().empty() && host.news().empty());
    SH_CHECK(joiner.news().empty());
    // The host sets 3: one change, told once.
    sm::set_saved_map_var(0, 1, 3);
    const std::vector<net::MapVarChange> from_host = host.news();
    SH_CHECK((from_host == std::vector<net::MapVarChange>{{0, 1, 3}}));
    SH_CHECK(host.news().empty());
    // The joiner (his game still at 0) takes it and does not tell it back.
    sm::set_saved_map_var(0, 1, 0);
    SH_CHECK((joiner.take(over_the_wire(from_host)) == from_host));
    SH_CHECK(sm::saved_map_var_values(0)[1] == 3);
    SH_CHECK(joiner.news().empty());
    // The joiner sets 5: his request goes to the host, who takes it and sends it to everyone (the joiner too).
    sm::set_saved_map_var(1, 0, 5);
    SH_CHECK(joiner.pending());
    const std::vector<net::MapVarChange> request = joiner.news();
    SH_CHECK(!joiner.pending());
    SH_CHECK((request == std::vector<net::MapVarChange>{{1, 0, 5}}));
    sm::set_saved_map_var(1, 0, 0);
    const std::vector<net::MapVarChange> echo = host.take(over_the_wire(request));
    SH_CHECK(echo == request && sm::saved_map_var_values(1)[0] == 5);
    SH_CHECK(host.news().empty());
    SH_CHECK(joiner.take(over_the_wire(echo)) == echo && joiner.news().empty());
    // A late joiner takes every element; a variable his game does not have is not taken.
    const std::vector<net::MapVarChange> whole = MapVarSync::all();
    SH_CHECK(whole.size() == 4 && (whole[1] == net::MapVarChange{0, 1, 3}) && (whole[3] == net::MapVarChange{1, 0, 5}));
    MapVarSync late;
    SH_CHECK(late.take({{7, 0, 1}, {0, 9, 1}}).empty());
    SH_CHECK(late.take(over_the_wire(whole)).size() == 4 && late.news().empty());
    sm::set_saved_map_vars_for_test({}, true);
}
