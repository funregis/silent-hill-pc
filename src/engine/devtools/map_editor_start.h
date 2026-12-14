// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// What the command line asked of the map editor (--mapeditor, --map, --mod, --mapeditor-mcp): read by the start-up
// (the mod is switched on for this run, the map is the one to open) and by the tools module, which opens the editor
// as soon as the map is in play. Header only, like tool_mode.h.

#pragma once

#include <string>

namespace sh::devtools {

struct MapEditorStart {
    bool requested = false;  // --mapeditor
    std::string map;         // --map <name>; empty: the start map
    std::string mod;         // --mod <id or folder>; empty: chosen in the editor
    std::string story;       // --story <id>; empty: the edited mod's own story, when it declares one
    bool automation = false;  // --mapeditor-mcp: the automation server listens
    int automation_port = 8765;
    // The editor has not opened yet in this run: the tools module opens it once the map is in play.
    bool pending = false;
};

inline MapEditorStart& map_editor_start() {
    static MapEditorStart start;
    return start;
}

}  // namespace sh::devtools
