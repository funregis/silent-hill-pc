// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#pragma once

struct lua_State;

namespace sh::script {

class Host;

// Puts sh.weather.zone and its family into the sh table on top of the stack (the weather zones of the loaded map,
// src/engine/world/weather_zones.h).
void install_weather_family(lua_State* L, Host* host);

}  // namespace sh::script
