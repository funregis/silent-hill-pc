// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's "Unused files of the mod" (docs/modding/map-editor.md): the model files below the mod's
// convert/models that nothing in the mod names any more - what copies, renames, separations and combines leave
// behind - listed with the reason, previewed in the Model viewer, and moved into the backups, never deleted.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <imgui.h>

#include "engine/log/log.h"
#include "features/tools/asset_views.h"
#include "features/tools/map_editor_internal.h"

namespace sh::tools::mapedit {

namespace fs = std::filesystem;

namespace {

constexpr const char* kModelsFolder = "convert/models/";
constexpr const char* kSourceEnd = ".mesh.json";

bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

// `word` in `text` with no letter, digit or _ before it (and, with `whole`, none after it).
bool has_word(const std::string& text, const std::string& word, bool whole) {
    for (std::size_t at = 0; (at = text.find(word, at)) != std::string::npos; ++at) {
        const bool starts = at == 0 || !word_char(text[at - 1]);
        const std::size_t end = at + word.size();
        if (starts && (!whole || end >= text.size() || !word_char(text[end]))) return true;
    }
    return false;
}

struct Text {
    std::string relative, text;
    bool script = false, generator = false;
};

std::vector<Text> read_texts(const fs::path& root) {
    std::vector<Text> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator at(root, ec), end; !ec && at != end; at.increment(ec)) {
        const std::string name = at->path().filename().string();
        if (at->is_directory(ec)) {
            if (name.starts_with(".")) at.disable_recursion_pending();
            continue;
        }
        if (!at->is_regular_file(ec) || name.ends_with(kSourceEnd)) continue;
        const std::string ext = at->path().extension().string();
        const bool script = ext == ".lua", generator = ext == ".py" || ext == ".sh";
        if (!script && !generator && ext != ".json" && ext != ".cfg") continue;
        std::ifstream in(at->path(), std::ios::binary);
        Text t;
        t.text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        t.relative = fs::relative(at->path(), root, ec).generic_string();
        t.script = script;
        t.generator = generator;
        out.push_back(std::move(t));
    }
    return out;
}

std::string size_text(std::uintmax_t bytes) {
    char text[32];
    if (bytes >= 1024 * 1024) {
        std::snprintf(text, sizeof(text), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(text, sizeof(text), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    }
    return text;
}

bool placed_now(const std::string& file) {
    for (const auto& [map, document] : state().docs)
        for (const me::Item& it : document.items())
            if (it.kind == me::Kind::Model && it.source.file == file) return true;
    return false;
}

struct Window {
    bool open = false, scanned = false;
    std::vector<UnusedModel> list;
    std::vector<std::uint8_t> checked;
    int chosen = -1;
    std::string said;
};
Window s_window;

void rescan() {
    s_window.list = scan_unused();
    s_window.checked.assign(s_window.list.size(), 0);
    for (std::size_t i = 0; i < s_window.list.size(); ++i) s_window.checked[i] = s_window.list[i].sure ? 1 : 0;
    s_window.chosen = -1;
    s_window.scanned = true;
}

}  // namespace

std::vector<UnusedModel> scan_unused() {
    const State& s = state();
    std::vector<UnusedModel> out;
    if (s.mod_root.empty()) return out;
    const std::vector<Text> texts = read_texts(s.mod_root);
    std::size_t read = 0;
    std::string builder;
    for (const Text& t : texts) {
        if (!t.generator) ++read;
        if (t.script && builder.empty() &&
            (t.text.find("\".glb\"") != std::string::npos || t.text.find("'.glb'") != std::string::npos))
            builder = t.relative;
    }
    // A model is its .glb and, when the editor made it, the .mesh.json beside it.
    std::map<std::string, UnusedModel> models;
    std::error_code ec;
    const fs::path folder = s.mod_root / kModelsFolder;
    for (fs::recursive_directory_iterator at(folder, ec), end; !ec && at != end; at.increment(ec)) {
        if (!at->is_regular_file(ec)) continue;
        std::string relative = fs::relative(at->path(), folder, ec).generic_string();
        std::string key;
        bool source = false;
        if (relative.ends_with(kSourceEnd)) {
            key = relative.substr(0, relative.size() - std::string(kSourceEnd).size());
            source = true;
        } else if (relative.ends_with(".glb")) {
            key = relative.substr(0, relative.size() - 4);
        } else {
            continue;
        }
        UnusedModel& m = models[key];
        m.file = key + ".glb";
        m.files.push_back(kModelsFolder + relative);
        m.size += at->file_size(ec);
        const auto written = fs::last_write_time(at->path(), ec);
        const std::time_t when =
            std::chrono::system_clock::to_time_t(std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                written - fs::file_time_type::clock::now() + std::chrono::system_clock::now()));
        m.time = std::max(m.time, static_cast<long long>(when));
        m.editor_made = m.editor_made || source;
        m.has_glb = m.has_glb || !source;
    }
    for (auto& [key, m] : models) {
        const std::size_t slash = key.find_last_of('/');
        const std::string stem = slash == std::string::npos ? key : key.substr(slash + 1);
        const std::string named = stem + ".glb";
        bool used = placed_now(m.file);
        std::string word_in, made_by;
        for (const Text& t : texts) {
            if (used) break;
            if (t.generator) {
                if (made_by.empty() && has_word(t.text, stem, true)) made_by = t.relative;
                continue;
            }
            if (has_word(t.text, named, false)) {
                used = true;
            } else if (word_in.empty() && has_word(t.text, stem, true)) {
                word_in = t.relative;
            }
        }
        if (used) continue;
        std::sort(m.files.begin(), m.files.end());
        if (!word_in.empty()) {
            m.why = "not sure: no file names " + named + ", but " + word_in + " has the word " + stem;
        } else if (!builder.empty()) {
            m.why = "not sure: no file names " + named + ", but the script " + builder + " builds model names";
        } else if (!made_by.empty()) {
            m.why = "not sure: nothing names " + named + "; the mod's generator " + made_by + " makes it";
        } else if (!m.editor_made) {
            m.why = "not sure: nothing names " + named + ", but the editor did not make it (no .mesh.json beside it)";
        } else {
            m.sure = true;
            m.why = "a mesh of the editor that none of the " + std::to_string(read) +
                    " json, lua and cfg files of the mod names, and no map being edited places";
        }
        out.push_back(std::move(m));
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const UnusedModel& a, const UnusedModel& b) { return a.sure > b.sure; });
    return out;
}

Result<std::string> clean_unused(const std::vector<std::string>& files) {
    using R = Result<std::string>;
    State& s = state();
    // Only what a scan of this moment still calls unused: the list on the screen may be old.
    std::vector<std::string> gone;
    std::vector<std::string> models;
    for (const UnusedModel& m : scan_unused()) {
        if (std::find(files.begin(), files.end(), m.file) == files.end()) continue;
        gone.insert(gone.end(), m.files.begin(), m.files.end());
        models.push_back(m.file);
    }
    if (gone.empty()) return R::ok("nothing to clean: none of these files is unused now");
    const Result<std::string> backup = me::retire_files(s.mod_root, gone);
    if (!backup) return R::fail(backup.error());
    std::string said = "moved " + std::to_string(gone.size()) + " unused file" + (gone.size() == 1 ? "" : "s") +
                       " to .editor_backups/" + backup.value() + "/" + std::string(me::kRetiredFolder) +
                       " (Backups, restore puts them back)";
    // The folder kept in step holds the same leftovers.
    std::error_code ec;
    if (!s.sync_to.empty() && fs::is_directory(fs::path(s.sync_to), ec) &&
        !fs::equivalent(fs::path(s.sync_to), s.mod_root, ec)) {
        const Result<std::string> there = me::retire_files(fs::path(s.sync_to), gone);
        if (!there) {
            said += "; in " + s.sync_to + ": " + there.error();
        } else if (!there.value().empty()) {
            said += "; the same in " + s.sync_to;
        }
    }
    // An undo may place such a mesh again: the next save then writes its files anew.
    for (const std::string& file : models)
        if (const auto found = s.meshes.find(file); found != s.meshes.end()) found->second.on_disk = false;
    SH_LOG("[MAPEDIT] %s", said.c_str());
    return R::ok(std::move(said));
}

Result<std::string> clean_unused_after_save() {
    std::vector<std::string> files;
    for (const UnusedModel& m : scan_unused())
        if (m.sure) files.push_back(m.file);
    if (files.empty()) return Result<std::string>::ok({});
    return clean_unused(files);
}

void open_unused_window() {
    s_window.open = true;
    s_window.scanned = false;
    s_window.said.clear();
}

void draw_unused_window() {
    if (!s_window.open) return;
    State& s = state();
    if (!s_window.scanned) rescan();
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760.0f * ui_scale(), 420.0f * ui_scale()), ImGuiCond_Appearing);
    if (!ImGui::Begin("Unused files of the mod", &s_window.open)) {
        ImGui::End();
        return;
    }
    ImGui::TextWrapped(
        "Model files below %s of the mod %s that nothing in the mod names: no map's objects, no item "
        "or character data, no script, not mod.json. Click a row: the Model viewer shows the model.",
        kModelsFolder, s.mod_id.c_str());
    ImGui::TextWrapped(
        "Cleaning MOVES the checked files to .editor_backups/<date_time>/unused/ in the mod. Nothing is "
        "deleted: Backups, restore puts them back.");
    if (ImGui::Button("scan again")) rescan();
    ImGui::SameLine();
    if (ImGui::Button("select all"))
        for (std::size_t i = 0; i < s_window.list.size(); ++i) s_window.checked[i] = 1;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("the \"not sure\" ones too: look at each before cleaning");
    ImGui::SameLine();
    if (ImGui::Button("only the sure ones"))
        for (std::size_t i = 0; i < s_window.list.size(); ++i) s_window.checked[i] = s_window.list[i].sure ? 1 : 0;
    ImGui::SameLine();
    if (ImGui::Button("none")) std::fill(s_window.checked.begin(), s_window.checked.end(), 0);
    std::size_t count = 0;
    std::uintmax_t bytes = 0, all_bytes = 0;
    for (std::size_t i = 0; i < s_window.list.size(); ++i) {
        all_bytes += s_window.list[i].size;
        if (s_window.checked[i] == 0) continue;
        count += s_window.list[i].files.size();
        bytes += s_window.list[i].size;
    }
    const float below = ImGui::GetFrameHeightWithSpacing() * 3.2f;
    if (s_window.list.empty()) {
        ImGui::TextDisabled("nothing unused: every model file of the mod is named somewhere");
    } else if (ImGui::BeginTable("unused", 4,
                                 ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                                     ImGuiTableFlags_Resizable,
                                 ImVec2(0, -below))) {
        ImGui::TableSetupColumn("file", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("size", ImGuiTableColumnFlags_WidthStretch, 0.7f);
        ImGui::TableSetupColumn("changed", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("why", ImGuiTableColumnFlags_WidthStretch, 4.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        list_begin(true);
        bool sure_head = false, unsure_head = false;
        for (std::size_t i = 0; i < s_window.list.size(); ++i) {
            const UnusedModel& m = s_window.list[i];
            bool& head = m.sure ? sure_head : unsure_head;
            if (!head) {
                head = true;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.3f, 1.0f), "%s",
                                   m.sure ? "Unused (the editor left them)" : "Not sure (look first)");
            }
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(i));
            bool on = s_window.checked[i] != 0;
            if (ImGui::Checkbox("##on", &on)) s_window.checked[i] = on ? 1 : 0;
            ImGui::SameLine();
            const std::string label =
                m.file + (m.editor_made ? (m.has_glb ? "  + .mesh.json" : "  (.mesh.json only)") : "");
            const bool clicked = ImGui::Selectable(label.c_str(), s_window.chosen == static_cast<int>(i));
            if (list_row(s_window.chosen == static_cast<int>(i), m.file) || clicked) {
                s_window.chosen = static_cast<int>(i);
                if (m.has_glb) {
                    const std::size_t slash = m.file.find_last_of('/');
                    const std::string stem =
                        m.file.substr(slash == std::string::npos ? 0 : slash + 1,
                                      m.file.size() - 4 - (slash == std::string::npos ? 0 : slash + 1));
                    assets::view_library_model(kModelsFolder + m.file, stem + "/#0");
                    list_keep_focus();
                }
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(size_text(m.size).c_str());
            ImGui::TableNextColumn();
            char date[32] = "";
            const std::time_t when = static_cast<std::time_t>(m.time);
            std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", std::localtime(&when));
            ImGui::TextUnformatted(date);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(m.why.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", m.why.c_str());
        }
        (void)list_end();
        ImGui::EndTable();
    }
    ImGui::Text("%zu models listed, %s; checked: %zu files, %s", s_window.list.size(), size_text(all_bytes).c_str(),
                count, size_text(bytes).c_str());
    ImGui::BeginDisabled(count == 0);
    if (ImGui::Button("clean the checked (moves them to the backups)")) {
        std::vector<std::string> files;
        for (std::size_t i = 0; i < s_window.list.size(); ++i)
            if (s_window.checked[i] != 0) files.push_back(s_window.list[i].file);
        defer([files] {
            const Result<std::string> done = clean_unused(files);
            s_window.said = done ? done.value() : done.error();
            state().status = s_window.said;
            rescan();
        });
    }
    ImGui::EndDisabled();
    if (!s_window.said.empty()) ImGui::TextWrapped("%s", s_window.said.c_str());
    ImGui::End();
}

}  // namespace sh::tools::mapedit
