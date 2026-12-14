// SPDX-License-Identifier: GPL-3.0-or-later
//
// The arguments the game is started with: GNU-style long options, a value either as the next argument or after "="
// ("--renderer vulkan", "--renderer=vulkan").
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace sh::app {

struct CommandLine {
    enum class Action {
        Run,
        ShowHelp,          // -h, --help
        ShowVersion,       // --version
        InstallDesktop,    // --install-desktop
        UninstallDesktop,  // --uninstall-desktop
    };

    Action action = Action::Run;
    std::optional<std::string> data_dir;       // --data-dir <dir>
    std::optional<std::string> image;          // --image <file>
    std::optional<std::string> renderer;       // --renderer <name>
    std::optional<std::string> command_file;   // --console-script <file>
    std::optional<std::string> command_inbox;  // --command-inbox <dir>
    bool reimport = false;                     // --reimport
    bool quit_after_import = false;            // --quit-after-import
    bool dialogs_to_console = false;           // --dialogs-to-console
    bool skip_to_game = false;                 // --skip-title
    bool setup = false;                        // --setup
    std::optional<std::string> setup_script;   // --setup-script <file>
    std::optional<std::string> import_script;  // --import-script <file>
    bool map_editor = false;                   // --mapeditor
    bool list_mods = false;                    // --list-mods: print the mods found and leave
    std::optional<std::string> map;            // --map <name>
    std::optional<std::string> mod;            // --mod <id or folder>
    std::optional<std::string> story;          // --story <id>: the story the map editor holds the map in
    std::optional<int> map_editor_mcp;         // --mapeditor-mcp[=port]
    std::vector<std::string> unknown;          // words the parser did not take, for one warning at start
};

CommandLine parse_command_line(int argc, const char* const* argv);

const char* usage_text();

}  // namespace sh::app
