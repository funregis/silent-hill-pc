// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's copies of one mesh (docs/modding/map-editor.md): placed models that draw the same file change
// together when its points are edited. Here are the note that says how many draw it, the window that gives the
// selected ones a mesh of their own, and the question asked on entering a shared mesh.

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "features/tools/map_editor_internal.h"

namespace sh::tools::mapedit {

namespace {

struct UniqueAsk {
    bool open = false, appearing = false;
    std::vector<std::string> keys;
    char text[48] = "";
    bool each = false;
    int shared = 0;  // how many of the keys draw a mesh something else draws
    std::string error;
    std::function<void()> then;
};
UniqueAsk s_unique;

struct EnterAsk {
    bool open = false, appearing = false;
    std::string key;
    int users = 0;
    bool remember = false;
    std::function<void()> enter;
};
EnterAsk s_enter;

std::string file_of(const std::string& key) {
    const me::Item* it = doc() != nullptr ? doc()->find(key) : nullptr;
    return it != nullptr && it->kind == me::Kind::Model ? it->source.file : std::string();
}

void run_unique(const std::vector<std::string>& keys, const std::string& name, bool each,
                const std::function<void()>& then) {
    const Result<std::string> made = make_unique(keys, name, each);
    state().status = made ? made.value() : made.error();
    if (made && then) then();
}

}  // namespace

bool shares_mesh(const std::vector<std::string>& keys) {
    return std::any_of(keys.begin(), keys.end(), [](const std::string& key) { return mesh_users(file_of(key)) > 1; });
}

void ask_unique(const std::vector<std::string>& keys) {
    s_unique = UniqueAsk{};
    for (const std::string& key : keys)
        if (mesh_users(file_of(key)) > 1) s_unique.keys.push_back(key);
    if (s_unique.keys.empty()) {
        state().status = "own mesh: nothing else draws the selected meshes, each is its own already";
        return;
    }
    s_unique.shared = static_cast<int>(s_unique.keys.size());
    std::snprintf(s_unique.text, sizeof(s_unique.text), "%s",
                  suggest_unique_name(file_of(s_unique.keys.front())).c_str());
    if (!state().ask_names && s_unique.shared == 1) {
        // The names are not asked: the suggested one at once. Several still need the choice below.
        defer([keys = s_unique.keys] { run_unique(keys, {}, false, {}); });
        s_unique = UniqueAsk{};
        return;
    }
    s_unique.open = s_unique.appearing = true;
}

void draw_unique_window() {
    State& s = state();
    if (s_unique.open) {
        constexpr const char* kTitle = "A mesh of its own";
        if (s_unique.appearing) ImGui::OpenPopup(kTitle);
        const ImGuiViewport* view = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (!s_unique.appearing) s_unique.open = false;
        } else {
            const std::string file = file_of(s_unique.keys.front());
            ImGui::Text("The mesh %s is drawn by %d objects: editing its points changes them all.", file.c_str(),
                        mesh_users(file));
            ImGui::TextUnformatted(
                s_unique.shared == 1 ? "The selected object gets a copy of it; the others keep the old one. Its name:"
                                     : "The selected objects get a copy of it; the others keep the old one. Its name:");
            if (s_unique.appearing) ImGui::SetKeyboardFocusHere();
            s_unique.appearing = false;
            ImGui::SetNextItemWidth(320.0f * ui_scale());
            bool accept = ImGui::InputText("##name", s_unique.text, sizeof(s_unique.text),
                                           ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (s_unique.shared > 1) {
                int each = s_unique.each ? 1 : 0;
                ImGui::RadioButton("one new mesh the selected objects share", &each, 0);
                ImGui::RadioButton("a separate mesh for each of them (the name, then _2, _3 ...)", &each, 1);
                s_unique.each = each != 0;
            }
            if (!s_unique.error.empty())
                ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", s_unique.error.c_str());
            accept = ImGui::Button("OK (Enter)") || accept || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                     ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
            ImGui::SameLine();
            const bool cancel = ImGui::Button("Cancel (Esc)") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            if (accept) {
                const Result<std::string> made = make_unique(s_unique.keys, s_unique.text, s_unique.each);
                if (!made) {
                    s_unique.error = made.error();
                } else {
                    s.status = made.value();
                    const std::function<void()> then = std::move(s_unique.then);
                    s_unique = UniqueAsk{};
                    ImGui::CloseCurrentPopup();
                    if (then) defer(then);
                }
            } else if (cancel) {
                s_unique = UniqueAsk{};
                s.status = "given up: nothing was changed";
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
    if (!s_enter.open) return;
    constexpr const char* kTitle = "This mesh is shared";
    if (s_enter.appearing) ImGui::OpenPopup(kTitle);
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!s_enter.appearing) s_enter.open = false;
        return;
    }
    s_enter.appearing = false;
    ImGui::Text("%d objects draw the mesh %s: a change of its points shows on every one of them.", s_enter.users,
                file_of(s_enter.key).c_str());
    char all[64];
    std::snprintf(all, sizeof(all), "edit all %d copies", s_enter.users);
    const bool edit_all = ImGui::Button(all);
    ImGui::SameLine();
    const bool own = ImGui::Button("make this one its own mesh");
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel (Esc)") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    ImGui::Checkbox("remember my choice (Map editor panel: \"a mesh other copies draw\")", &s_enter.remember);
    if (edit_all || own || cancel) {
        const EnterAsk ask = std::exchange(s_enter, EnterAsk{});
        ImGui::CloseCurrentPopup();
        if (!cancel && ask.remember) s.shared_mesh_choice = own ? 2 : 1;
        if (edit_all) {
            defer(ask.enter);
        } else if (own) {
            // The name is asked like any new mesh's, then the mesh is entered.
            defer([ask] {
                ask_unique({ask.key});
                if (s_unique.open) {
                    s_unique.then = ask.enter;
                } else {
                    defer(ask.enter);
                }
            });
        }
    }
    ImGui::EndPopup();
}

bool shared_mesh_gate(const std::string& key, std::function<void()> enter) {
    State& s = state();
    const int users = mesh_users(file_of(key));
    // An open mesh entered again (another kind of part) was answered already.
    if (users <= 1 || s.edit_key == key || s.shared_mesh_choice == 1) return false;
    if (s.shared_mesh_choice == 2) {
        run_unique({key}, {}, false, enter);
        return true;
    }
    s_enter = EnterAsk{};
    s_enter.open = s_enter.appearing = true;
    s_enter.key = key;
    s_enter.users = users;
    s_enter.enter = std::move(enter);
    return true;
}

void draw_mesh_users_rows(const std::string& key) {
    State& s = state();
    const std::string file = file_of(key);
    const int users = mesh_users(file);
    if (users <= 1) return;
    ImGui::PushID("mesh users");
    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "this mesh is used by %d objects", users);
    ImGui::SameLine();
    if (ImGui::SmallButton("select them")) {
        std::vector<std::string> keys;
        for (const me::Item& it : doc()->items())
            if (it.kind == me::Kind::Model && it.source.file == file) keys.push_back(it.key);
        defer([keys] { select(keys); });
        s.status = std::to_string(keys.size()) + " objects of this map draw " + file;
    }
    if (ImGui::Button("make this copy its own mesh")) defer([keys = s.selection] { ask_unique(keys); });
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The selected object (or objects) gets a copy of the mesh under a new name and draws it;\n"
            "the other copies keep the old one, so editing points here no longer changes them.\n"
            "Nothing moves in the picture. One step of the undo list.");
    ImGui::PopID();
}

}  // namespace sh::tools::mapedit
