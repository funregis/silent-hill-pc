// The keys of the editor's lists: one behaviour for every list, kept here so no list grows its own.

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <vector>

#include <imgui.h>

#include "features/tools/map_editor_internal.h"

namespace sh::tools::mapedit {

namespace {

struct Recorded {
    int frame = -1;
    int count = 0;
    int selected = -1;
    int target = -1;
    bool letters = false;
    std::vector<std::string> names;
    std::string typed;
    double typed_at = 0.0;
};

std::map<ImGuiID, Recorded> s_lists;
Recorded* s_open = nullptr;
int s_focus_frame = -100;
int s_letters_frame = -100;
ImGuiID s_keep = 0;
int s_keep_frames = 0;

void keep_focus_now() {
    if (s_keep_frames <= 0 || ImGui::GetID("##listfocus") != s_keep) return;
    ImGui::SetWindowFocus();
    --s_keep_frames;
}

bool starts_with_nocase(const std::string& text, const std::string& head) {
    if (head.size() > text.size()) return false;
    for (std::size_t i = 0; i < head.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(head[i])))
            return false;
    return true;
}

bool holds_nocase(const std::string& text, const std::string& part) {
    return std::search(text.begin(), text.end(), part.begin(), part.end(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           }) != text.end();
}

// The text input of the platform runs only for a text field, so a letter typed at a list is read from its key.
char typed_letter() {
    for (int k = ImGuiKey_A; k <= ImGuiKey_Z; ++k)
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false)) return static_cast<char>('a' + (k - ImGuiKey_A));
    for (int k = ImGuiKey_0; k <= ImGuiKey_9; ++k)
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false)) return static_cast<char>('0' + (k - ImGuiKey_0));
    return 0;
}

bool focused() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || io.KeyCtrl || io.KeyAlt || ImGui::IsMouseDown(ImGuiMouseButton_Right)) return false;
    return ImGui::IsWindowFocused() && !view_flies();
}

// The row the keys of this frame lead to, or -1: `typed` and `typed_at` are the list's letters so far.
int step(int count, int current, bool* enter, const std::function<std::string(int)>& name, std::string& typed,
         double& typed_at) {
    if (enter != nullptr) *enter = false;
    if (!focused()) return -1;
    s_focus_frame = ImGui::GetFrameCount();
    if (name) s_letters_frame = s_focus_frame;
    if (enter != nullptr)
        *enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    if (count <= 0) return -1;
    const int page =
        std::max(1, static_cast<int>(ImGui::GetWindowHeight() / ImGui::GetTextLineHeightWithSpacing()) - 1);
    int to = current;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) to = current < 0 ? 0 : current + 1;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) to = current < 0 ? count - 1 : current - 1;
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) to = std::max(current, 0) + page;
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) to = std::max(current, 0) - page;
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) to = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_End, false)) to = count - 1;
    if (const char c = name ? typed_letter() : 0; c != 0) {
        if (ImGui::GetTime() - typed_at > 0.9) typed.clear();
        typed += c;
        typed_at = ImGui::GetTime();
        int found = -1;
        for (int pass = 0; pass < 2 && found < 0; ++pass)
            for (int i = 0; i < count && found < 0; ++i) {
                const std::string text = name(i);
                if (pass == 0 ? starts_with_nocase(text, typed) : holds_nocase(text, typed)) found = i;
            }
        if (found >= 0) to = found;
    }
    to = std::clamp(to, 0, count - 1);
    return to == current ? -1 : to;
}

}  // namespace

ListKeys list_keys(int count, int current, const std::function<std::string(int)>& name) {
    keep_focus_now();
    Recorded& r = s_lists[ImGui::GetID("##listkeys")];
    ListKeys out;
    out.index = step(count, current, &out.enter, name, r.typed, r.typed_at);
    if (out.index >= 0) {
        // Rows of one height: the row is brought into view by its number, drawn or not.
        const float row = ImGui::GetTextLineHeightWithSpacing();
        const float top = row * static_cast<float>(out.index);
        const float height = ImGui::GetWindowHeight() - 2.0f * ImGui::GetStyle().WindowPadding.y;
        if (top < ImGui::GetScrollY()) ImGui::SetScrollY(top);
        if (top + row > ImGui::GetScrollY() + height) ImGui::SetScrollY(top + row - height);
    }
    return out;
}

void list_begin(bool letters) {
    keep_focus_now();
    Recorded& r = s_lists[ImGui::GetID("##listrows")];
    r.frame = ImGui::GetFrameCount();
    r.count = 0;
    r.selected = -1;
    r.letters = letters;
    r.names.clear();
    s_open = &r;
}

bool list_row(bool selected, const std::string& name) {
    if (s_open == nullptr) return false;
    Recorded& r = *s_open;
    const int at = r.count++;
    if (selected) r.selected = at;
    if (r.letters) r.names.push_back(name);
    if (at != r.target) return false;
    r.target = -1;
    // The row the keys went to stays in view, moved no farther than it has to.
    const float top = ImGui::GetItemRectMin().y, bottom = ImGui::GetItemRectMax().y;
    const float from = ImGui::GetWindowPos().y + ImGui::GetStyle().WindowPadding.y;
    const float to = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y;
    if (top < from) ImGui::SetScrollY(ImGui::GetScrollY() - (from - top));
    if (bottom > to) ImGui::SetScrollY(ImGui::GetScrollY() + (bottom - to));
    return true;
}

bool list_end() {
    if (s_open == nullptr) return false;
    Recorded& r = *s_open;
    s_open = nullptr;
    bool enter = false;
    std::function<std::string(int)> name;
    if (r.letters) name = [&r](int i) { return r.names[static_cast<std::size_t>(i)]; };
    // The rows are known only once they are drawn: the keys choose the row the next frame acts on.
    r.target = step(r.count, r.selected, &enter, name, r.typed, r.typed_at);
    return enter && r.selected >= 0;
}

void list_keep_focus() {
    s_keep = ImGui::GetID("##listfocus");
    // A window that appears takes the keyboard on its first frames.
    s_keep_frames = 3;
}

bool list_holds_keys() { return ImGui::GetFrameCount() - s_focus_frame <= 1; }

bool list_takes_letter() { return ImGui::GetFrameCount() - s_letters_frame <= 1 && typed_letter() != 0; }

}  // namespace sh::tools::mapedit

namespace sh::tools {

bool list_has_keys() { return mapedit::list_holds_keys(); }

}  // namespace sh::tools
