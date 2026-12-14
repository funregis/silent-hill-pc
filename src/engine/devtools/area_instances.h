// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// Where the cells of an area file (maps/areas/<AREA>.glb of the import) place their models: the map editor shows
// the game's own geometry as these pieces, so one of them can be picked and copied into a mod as a world object
// drawn from the same model ("map_model"). Only the file's JSON is read; the meshes stay with the scene.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "formats/common/status.h"

namespace sh::devtools {

struct AreaInstance {
    std::string cell;                // "THR0205"
    std::string model;               // "GAKU02_N"
    std::array<double, 3> position;  // metres, the game's axes (y down)
    double yaw = 0.0;                // degrees, as a world object's y rotation
    bool upright = true;             // false: the file turns or sizes it in a way a y rotation does not say
};

struct AreaCell {
    std::string name;
    int cell_x = 0, cell_z = 0;
};

struct AreaIndex {
    std::vector<AreaCell> cells;
    std::vector<AreaInstance> instances;
};

Result<AreaIndex> read_area_index(std::span<const std::uint8_t> glb);

}  // namespace sh::devtools
