// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// The map editor's own windows (docs/modding/map-editor.md): the strip of tool buttons at the left edge of the
// picture, the line at the bottom that says what the tool expects, the Layers panel with what each colour over the
// picture means, and the help. The buttons' pictures are drawn with lines: the editor ships no picture files.

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "engine/log/sh_log.h"
#include "features/tools/map_editor_internal.h"
#include "features/tools/tools_internal.h"

namespace sh::tools::mapedit {

namespace {

struct ToolInfo {
    Tool tool;
    const char* name;
    const char* key;   // shown in the tooltip and the help
    const char* hint;  // what it expects of the pointer
};

constexpr ToolInfo kTools[] = {
    {Tool::Select, "Select", "1", "click: select; Shift adds, Ctrl takes away; drag: a rectangle"},
    {Tool::Move, "Move", "2",
     "drag an arrow (one axis) or the yellow knob (level); Shift+drag carries a copy; Ctrl turns the snapping around"},
    {Tool::Rotate, "Rotate", "3",
     "drag a ring: green turns about the upright axis, red and blue tilt the models about x and z; Shift+drag turns a "
     "copy"},
    {Tool::Scale, "Scale", "4", "drag the white knob: size about the middle of the selection; Shift+drag sizes a copy"},
    {Tool::Extrude, "Extrude", "E", "select faces or edges, then drag the arrow: they move out on new points"},
    {Tool::DrawPolygon, "Draw polygon", "P (Shift+P with faces selected)",
     "click the corners (they snap to points of the mesh and to the grid); Enter, a double click or a click on the "
     "first corner closes"},
    {Tool::Cut, "Knife: add points, split", "K",
     "click an edge, a face or a point: a new point there (the yellow dot shows where); each next click cuts the "
     "faces along the line from the one before; Enter, Esc or a right click ends the line. On a model not open yet "
     "the first click opens it; on a collision floor two clicks cut it in two"},
    {Tool::Paint, "Paint texture", "B", "click a face: it takes the brush's picture (the Textures panel)"},
    {Tool::Eyedropper, "Eyedropper", "I",
     "click a face of the game or of a mesh: its picture and density become the brush"},
    {Tool::AddQuad, "Add quad", "", "click: a level rectangle there (the sizes are in the Mesh panel)"},
    {Tool::AddBox, "Add box", "", "click: a box standing there"},
    {Tool::AddPlane, "Add plane", "", "two clicks: an upright rectangle from the first to the second"},
    {Tool::AddStairs, "Add stairs", "", "click: stairs rising away from the camera"},
    {Tool::AddWallStrip, "Add wall strip", "",
     "click the line on the ground; Enter or a double click ends: an upright rectangle on every part"},
    {Tool::CollisionFloor, "Collision floor", "",
     "click its corners on the model (each takes the height under it); Enter ends: two clicks are a rectangle, "
     "more are its outline"},
    {Tool::FloorRamp, "Ramp between two edges", "",
     "click the bottom edge of the stairs on the model, then the top edge: a ramp as wide as they are"},
    {Tool::Meet, "Corner onto corner", "",
     "click a corner of the selection, then the corner it has to meet: the selection moves whole"},
    {Tool::WalkHere, "Walk here", "", "click a place: the game plays from there; F2 comes back"},
    {Tool::Weld, "Weld close points", "",
     "the places where points of the open mesh lie in each other are marked red: click a mark to make its points "
     "one, Enter welds them all (the Mesh panel has the distance). Several meshes are combined first (Ctrl+J)"},
    {Tool::CollisionWall, "Collision wall", "",
     "click the line on the ground; Enter or a double click ends: a wall nobody walks through"},
    {Tool::Measure, "Measure", "R", "two clicks: the distance between them"},
    {Tool::Uv, "Move the picture", "U",
     "drag on a face: its picture slides; Shift+drag turns it, Ctrl+drag sizes it; arrows: a texel (Shift: eight)"},
};

const ToolInfo& info_of(Tool tool) {
    for (const ToolInfo& t : kTools)
        if (t.tool == tool) return t;
    return kTools[0];
}

float button_side() { return 30.0f * ui_scale(); }

ImU32 u32(const Color& c, float alpha = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, c.a * alpha));
}

enum class Icon : int {
    Select,
    Move,
    Rotate,
    Scale,
    Extrude,
    DrawPolygon,
    Cut,
    Paint,
    Eyedropper,
    AddQuad,
    AddBox,
    AddPlane,
    AddStairs,
    AddWallStrip,
    CollisionFloor,
    CollisionWall,
    Measure,
    Uv,
    FloorRamp,
    Meet,
    WalkHere,
    Weld,
    Object,
    Vertex,
    Edge,
    Face,
    Delete,
    Help,
    Grid,
    Layers
};

// A button's picture inside the square at `o` of side `s`; the coordinates below are parts of the side.
void draw_icon(ImDrawList* dl, ImVec2 o, float s, Icon icon, ImU32 ink) {
    const auto P = [o, s](float x, float y) { return ImVec2(o.x + x * s, o.y + y * s); };
    const float w = std::max(1.5f, s * 0.06f);
    const ImU32 soft = (ink & 0x00FFFFFFu) | 0x60000000u;
    const auto arrow = [&](ImVec2 from, ImVec2 to) {
        dl->AddLine(from, to, ink, w);
        const float dx = to.x - from.x, dy = to.y - from.y, len = std::max(1e-3f, std::hypot(dx, dy));
        const float ux = dx / len, uy = dy / len, h = s * 0.16f;
        dl->AddTriangleFilled(to, ImVec2(to.x - ux * h - uy * h * 0.6f, to.y - uy * h + ux * h * 0.6f),
                              ImVec2(to.x - ux * h + uy * h * 0.6f, to.y - uy * h - ux * h * 0.6f), ink);
    };
    const auto cube = [&](ImU32 colour) {
        dl->AddRect(P(0.22f, 0.36f), P(0.66f, 0.80f), colour, 0, 0, w);
        dl->AddLine(P(0.22f, 0.36f), P(0.38f, 0.20f), colour, w);
        dl->AddLine(P(0.66f, 0.36f), P(0.82f, 0.20f), colour, w);
        dl->AddLine(P(0.66f, 0.80f), P(0.82f, 0.64f), colour, w);
        dl->AddLine(P(0.38f, 0.20f), P(0.82f, 0.20f), colour, w);
        dl->AddLine(P(0.82f, 0.20f), P(0.82f, 0.64f), colour, w);
    };
    switch (icon) {
        case Icon::Select: {
            const ImVec2 pts[] = {P(0.28f, 0.16f), P(0.28f, 0.78f), P(0.44f, 0.62f), P(0.56f, 0.86f),
                                  P(0.66f, 0.80f), P(0.54f, 0.58f), P(0.76f, 0.58f)};
            dl->AddPolyline(pts, 7, ink, ImDrawFlags_Closed, w);
            break;
        }
        case Icon::Move:
            arrow(P(0.5f, 0.5f), P(0.5f, 0.12f));
            arrow(P(0.5f, 0.5f), P(0.5f, 0.88f));
            arrow(P(0.5f, 0.5f), P(0.12f, 0.5f));
            arrow(P(0.5f, 0.5f), P(0.88f, 0.5f));
            break;
        case Icon::Rotate:
            dl->PathArcTo(P(0.5f, 0.52f), s * 0.3f, 0.6f, 5.4f, 24);
            dl->PathStroke(ink, 0, w);
            arrow(P(0.70f, 0.24f), P(0.76f, 0.40f));
            break;
        case Icon::Scale:
            dl->AddRect(P(0.16f, 0.50f), P(0.50f, 0.84f), ink, 0, 0, w);
            dl->AddRect(P(0.16f, 0.16f), P(0.84f, 0.84f), soft, 0, 0, w);
            arrow(P(0.50f, 0.50f), P(0.80f, 0.20f));
            break;
        case Icon::Extrude:
            dl->AddRect(P(0.22f, 0.58f), P(0.78f, 0.84f), ink, 0, 0, w);
            dl->AddRect(P(0.22f, 0.36f), P(0.78f, 0.58f), soft, 0, 0, w);
            arrow(P(0.5f, 0.52f), P(0.5f, 0.10f));
            break;
        case Icon::DrawPolygon: {
            const ImVec2 pts[] = {P(0.20f, 0.72f), P(0.30f, 0.26f), P(0.66f, 0.16f), P(0.84f, 0.52f), P(0.58f, 0.84f)};
            dl->AddPolyline(pts, 5, ink, ImDrawFlags_Closed, w);
            for (const ImVec2& p : pts) dl->AddCircleFilled(p, s * 0.07f, ink);
            break;
        }
        case Icon::Cut:
            // A face with a cut line through it and the points the knife left on it.
            dl->AddRect(P(0.16f, 0.22f), P(0.84f, 0.82f), soft, 0, 0, w);
            dl->AddLine(P(0.16f, 0.62f), P(0.50f, 0.42f), ink, w * 1.3f);
            dl->AddLine(P(0.50f, 0.42f), P(0.84f, 0.50f), ink, w * 1.3f);
            dl->AddCircleFilled(P(0.16f, 0.62f), w * 2.0f, ink);
            dl->AddCircleFilled(P(0.50f, 0.42f), w * 2.4f, ink);
            dl->AddCircleFilled(P(0.84f, 0.50f), w * 2.0f, ink);
            dl->AddLine(P(0.50f, 0.42f), P(0.50f, 0.10f), ink, w);
            dl->AddLine(P(0.40f, 0.10f), P(0.60f, 0.10f), ink, w);
            break;
        case Icon::Paint:
            dl->AddRectFilled(P(0.18f, 0.56f), P(0.82f, 0.84f), soft);
            dl->AddRect(P(0.18f, 0.56f), P(0.82f, 0.84f), ink, 0, 0, w);
            dl->AddLine(P(0.72f, 0.14f), P(0.46f, 0.46f), ink, w * 2.2f);
            dl->AddTriangleFilled(P(0.48f, 0.40f), P(0.36f, 0.58f), P(0.54f, 0.50f), ink);
            break;
        case Icon::Eyedropper:
            dl->AddLine(P(0.72f, 0.28f), P(0.30f, 0.70f), ink, w * 2.0f);
            dl->AddCircleFilled(P(0.76f, 0.24f), s * 0.11f, ink);
            dl->AddCircleFilled(P(0.24f, 0.78f), s * 0.06f, ink);
            break;
        case Icon::AddQuad: {
            const ImVec2 pts[] = {P(0.12f, 0.70f), P(0.36f, 0.36f), P(0.88f, 0.36f), P(0.64f, 0.70f)};
            dl->AddPolyline(pts, 4, ink, ImDrawFlags_Closed, w);
            break;
        }
        case Icon::AddBox:
            cube(ink);
            break;
        case Icon::AddPlane: {
            const ImVec2 pts[] = {P(0.24f, 0.84f), P(0.24f, 0.30f), P(0.76f, 0.14f), P(0.76f, 0.68f)};
            dl->AddPolyline(pts, 4, ink, ImDrawFlags_Closed, w);
            break;
        }
        case Icon::AddStairs: {
            const ImVec2 pts[] = {P(0.12f, 0.84f), P(0.12f, 0.66f), P(0.36f, 0.66f), P(0.36f, 0.48f),
                                  P(0.60f, 0.48f), P(0.60f, 0.30f), P(0.86f, 0.30f), P(0.86f, 0.84f)};
            dl->AddPolyline(pts, 8, ink, ImDrawFlags_Closed, w);
            break;
        }
        case Icon::AddWallStrip: {
            const ImVec2 low[] = {P(0.10f, 0.70f), P(0.40f, 0.86f), P(0.64f, 0.62f), P(0.90f, 0.72f)};
            const ImVec2 high[] = {P(0.10f, 0.26f), P(0.40f, 0.42f), P(0.64f, 0.18f), P(0.90f, 0.28f)};
            dl->AddPolyline(low, 4, ink, 0, w);
            dl->AddPolyline(high, 4, ink, 0, w);
            for (int i = 0; i < 4; ++i) dl->AddLine(low[i], high[i], ink, w);
            break;
        }
        case Icon::CollisionFloor: {
            const ImVec2 pts[] = {P(0.10f, 0.74f), P(0.34f, 0.34f), P(0.90f, 0.34f), P(0.66f, 0.74f)};
            dl->AddConvexPolyFilled(pts, 4, u32(kFloorColor, 0.35f));
            dl->AddPolyline(pts, 4, u32(kFloorColor), ImDrawFlags_Closed, w);
            break;
        }
        case Icon::FloorRamp: {
            const ImVec2 pts[] = {P(0.10f, 0.82f), P(0.52f, 0.82f), P(0.90f, 0.30f), P(0.48f, 0.30f)};
            dl->AddConvexPolyFilled(pts, 4, u32(kFloorColor, 0.35f));
            dl->AddPolyline(pts, 4, u32(kFloorColor), ImDrawFlags_Closed, w);
            dl->AddLine(P(0.52f, 0.82f), P(0.90f, 0.82f), soft, w);
            dl->AddLine(P(0.90f, 0.82f), P(0.90f, 0.30f), soft, w);
            break;
        }
        case Icon::Meet: {
            dl->AddRect(P(0.10f, 0.50f), P(0.46f, 0.86f), ink, 0.0f, 0, w);
            dl->AddRect(P(0.56f, 0.14f), P(0.90f, 0.48f), soft, 0.0f, 0, w);
            arrow(P(0.46f, 0.50f), P(0.56f, 0.48f));
            dl->AddCircleFilled(P(0.56f, 0.48f), s * 0.07f, ink);
            break;
        }
        case Icon::Weld: {
            dl->AddLine(P(0.12f, 0.78f), P(0.44f, 0.52f), soft, w);
            dl->AddLine(P(0.88f, 0.78f), P(0.56f, 0.52f), soft, w);
            dl->AddLine(P(0.50f, 0.14f), P(0.50f, 0.44f), soft, w);
            dl->AddCircleFilled(P(0.44f, 0.52f), s * 0.09f, IM_COL32(255, 70, 60, 255));
            dl->AddCircleFilled(P(0.56f, 0.52f), s * 0.09f, IM_COL32(255, 70, 60, 255));
            break;
        }
        case Icon::WalkHere: {
            dl->AddCircleFilled(P(0.50f, 0.20f), s * 0.09f, ink);
            dl->AddLine(P(0.50f, 0.30f), P(0.50f, 0.58f), ink, w);
            dl->AddLine(P(0.50f, 0.58f), P(0.36f, 0.86f), ink, w);
            dl->AddLine(P(0.50f, 0.58f), P(0.66f, 0.86f), ink, w);
            dl->AddLine(P(0.34f, 0.44f), P(0.68f, 0.40f), ink, w);
            break;
        }
        case Icon::CollisionWall: {
            const ImVec2 pts[] = {P(0.12f, 0.80f), P(0.12f, 0.44f), P(0.50f, 0.24f),
                                  P(0.88f, 0.40f), P(0.88f, 0.76f), P(0.50f, 0.60f)};
            dl->AddConvexPolyFilled(pts, 6, u32(kWallColor, 0.3f));
            dl->AddLine(pts[0], pts[5], u32(kWallColor), w * 1.8f);
            dl->AddLine(pts[5], pts[4], u32(kWallColor), w * 1.8f);
            dl->AddLine(pts[1], pts[2], u32(kWallColor, 0.7f), w);
            dl->AddLine(pts[2], pts[3], u32(kWallColor, 0.7f), w);
            break;
        }
        case Icon::Measure:
            dl->AddLine(P(0.14f, 0.78f), P(0.86f, 0.22f), ink, w);
            for (int i = 0; i <= 4; ++i) {
                const float t = static_cast<float>(i) / 4.0f;
                const ImVec2 at = P(0.14f + 0.72f * t, 0.78f - 0.56f * t);
                dl->AddLine(at, ImVec2(at.x + s * 0.07f, at.y + s * 0.09f), ink, w);
            }
            break;
        case Icon::Uv:
            // A picture's frame with a face laid on it askew.
            dl->AddRect(P(0.14f, 0.14f), P(0.86f, 0.86f), soft, 0, 0, w);
            dl->AddQuad(P(0.30f, 0.34f), P(0.70f, 0.26f), P(0.74f, 0.66f), P(0.34f, 0.72f), ink, w);
            dl->AddLine(P(0.52f, 0.50f), P(0.80f, 0.50f), ink, w);
            dl->AddLine(P(0.80f, 0.50f), P(0.72f, 0.43f), ink, w);
            dl->AddLine(P(0.80f, 0.50f), P(0.72f, 0.57f), ink, w);
            break;
        case Icon::Object:
            cube(ink);
            break;
        case Icon::Vertex:
            dl->AddRect(P(0.24f, 0.24f), P(0.76f, 0.76f), soft, 0, 0, w);
            dl->AddCircleFilled(P(0.24f, 0.24f), s * 0.10f, ink);
            dl->AddCircleFilled(P(0.76f, 0.24f), s * 0.06f, soft);
            dl->AddCircleFilled(P(0.24f, 0.76f), s * 0.06f, soft);
            dl->AddCircleFilled(P(0.76f, 0.76f), s * 0.06f, soft);
            break;
        case Icon::Edge:
            dl->AddRect(P(0.24f, 0.24f), P(0.76f, 0.76f), soft, 0, 0, w);
            dl->AddLine(P(0.24f, 0.24f), P(0.24f, 0.76f), ink, w * 2.4f);
            break;
        case Icon::Face:
            dl->AddRectFilled(P(0.24f, 0.24f), P(0.76f, 0.76f), soft);
            dl->AddRect(P(0.24f, 0.24f), P(0.76f, 0.76f), ink, 0, 0, w);
            break;
        case Icon::Delete:
            dl->AddLine(P(0.24f, 0.24f), P(0.76f, 0.76f), ink, w * 1.6f);
            dl->AddLine(P(0.76f, 0.24f), P(0.24f, 0.76f), ink, w * 1.6f);
            break;
        case Icon::Help: {
            const ImVec2 size = ImGui::CalcTextSize("?");
            dl->AddText(ImVec2(o.x + (s - size.x) * 0.5f, o.y + (s - size.y) * 0.5f), ink, "?");
            break;
        }
        case Icon::Layers:
            for (int i = 0; i < 3; ++i) {
                const float y = 0.30f + 0.17f * static_cast<float>(i);
                const ImVec2 pts[] = {P(0.5f, y - 0.14f), P(0.86f, y), P(0.5f, y + 0.14f), P(0.14f, y)};
                dl->AddPolyline(pts, 4, i == 0 ? ink : soft, ImDrawFlags_Closed, w);
            }
            break;
        case Icon::Grid:
            for (int i = 0; i < 4; ++i) {
                const float t = 0.2f + 0.2f * static_cast<float>(i);
                dl->AddLine(P(t, 0.2f), P(t, 0.8f), ink, w * 0.8f);
                dl->AddLine(P(0.2f, t), P(0.8f, t), ink, w * 0.8f);
            }
            break;
    }
}

// A square button with a drawn picture; `on` lights it. True when pressed.
bool icon_button(const char* id, Icon icon, bool on, const char* name, const char* key, const char* hint,
                 bool enabled = true) {
    const float side = button_side();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(side, side));
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    ImGui::EndDisabled();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 back = on ? IM_COL32(215, 160, 30, 255)
                          : (hovered && enabled ? IM_COL32(90, 90, 100, 255) : IM_COL32(48, 48, 54, 255));
    dl->AddRectFilled(at, ImVec2(at.x + side, at.y + side), back, 4.0f);
    if (on) dl->AddRect(at, ImVec2(at.x + side, at.y + side), IM_COL32(255, 235, 140, 255), 4.0f, 0, 2.0f);
    draw_icon(
        dl, at, side, icon,
        !enabled ? IM_COL32(120, 120, 120, 255) : (on ? IM_COL32(20, 20, 20, 255) : IM_COL32(235, 235, 235, 255)));
    if (hovered) {
        ImGui::BeginTooltip();
        if (key != nullptr && key[0] != '\0') {
            ImGui::Text("%s  (%s)", name, key);
        } else {
            ImGui::TextUnformatted(name);
        }
        if (hint != nullptr && hint[0] != '\0') {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
            ImGui::TextDisabled("%s", hint);
            ImGui::PopTextWrapPos();
        }
        ImGui::EndTooltip();
    }
    return pressed;
}

Icon icon_of(Tool tool) { return static_cast<Icon>(static_cast<int>(tool)); }

void legend_mark(const Color& c) {
    const float side = ImGui::GetFontSize() * 0.8f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(side, side));
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + side * 0.2f), ImVec2(at.x + side, at.y + side * 1.1f),
                                              ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 1.0f)), 2.0f);
    ImGui::SameLine();
}

void layer(const char* label, bool* on, const Color& c, const char* what) {
    legend_mark(c);
    ImGui::Checkbox(label, on);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", what);
}

void overlay_switch(const char* label, const char* id, const char* what) {
    bool on = overlay_enabled(id);
    if (ImGui::Checkbox(label, &on)) set_overlay_enabled(id, on);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", what);
}

}  // namespace

void place_panel(int column, float width, float height) {
    // The first frames of a run for each window: the host's own first placing has used up ImGui's "once", and a
    // window that sizes itself knows its width only after a frame.
    if (remember_window()) return;
    static std::map<ImGuiID, int> placed;
    int& frames = placed[ImGui::GetID("##placed")];
    if (frames >= 3) return;
    ++frames;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float gap = 8.0f * ui_scale(), top = ImGui::GetFrameHeight() + gap;
    if (column == 0) {
        // Beside the scene and the models lists, which stand at the left edge after the tool strip.
        ImGui::SetWindowPos(
            ImVec2(toolbar_width() + (state().compact ? 250.0f : 330.0f) * ui_scale() + gap * 2.0f, top));
    } else {
        // At the right edge, under the editor's own panel.
        ImGui::SetWindowPos(ImVec2(screen.x - ImGui::GetWindowWidth() - gap, top + 390.0f * ui_scale()));
    }
    if (width > 0.0f && height > 0.0f) ImGui::SetWindowSize(ImVec2(width * ui_scale(), height * ui_scale()));
}

float toolbar_width() {
    const ImGuiStyle& style = ImGui::GetStyle();
    return state().on ? button_side() * 2.0f + style.ItemSpacing.x + style.WindowPadding.x * 2.0f + 6.0f * ui_scale()
                      : 0.0f;
}

std::string tool_hint() {
    const State& s = state();
    const ToolInfo& t = info_of(s.tool);
    std::string out = std::string(t.name) + ": " + t.hint;
    if (!s.pending.empty())
        out += "  [" + std::to_string(s.pending.size()) + " point" + (s.pending.size() == 1 ? "" : "s") +
               "; Backspace takes one back, Esc drops them]";
    return out;
}

void draw_toolbar() {
    State& s = state();
    if (!s.on) return;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * ui_scale(), 4.0f * ui_scale()));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    // A strip of the window's left edge: the dock area and its panels begin to the right of it.
    if (ImGui::BeginViewportSideBar("##mapedit.toolbar", ImGui::GetMainViewport(), ImGuiDir_Left, toolbar_width(),
                                    flags)) {
        int column = 0;
        const auto next = [&column] {
            if (++column % 2 != 0) ImGui::SameLine();
        };
        const auto section = [&column](const char* title) {
            column = 0;
            ImGui::Spacing();
            ImGui::TextDisabled("%s", title);
        };
        const auto tool = [&](Tool t) {
            const ToolInfo& i = info_of(t);
            if (icon_button(i.name, icon_of(t), s.tool == t, i.name, i.key, i.hint)) set_tool(t);
            next();
        };
        const bool has_mesh = edit_session() != nullptr;

        ImGui::TextDisabled("Tool");
        for (const Tool t : {Tool::Select, Tool::Move, Tool::Rotate, Tool::Scale}) tool(t);

        section("Parts");
        const auto element = [&](Element e, Icon icon, const char* name, const char* key, const char* hint) {
            if (icon_button(name, icon, s.element == e, name, key, hint, true)) {
                if (e == Element::Object) {
                    leave_mesh();
                } else if (has_mesh) {
                    (void)edit_mesh(s.edit_key, e);
                } else if (s.selection.empty()) {
                    s.status = "select a model first: its points, edges and faces are then edited in place";
                } else {
                    open_mesh_named(s.selection.back(), e);
                }
            }
            next();
        };
        element(Element::Object, Icon::Object, "Whole things", "Tab", "a click selects placed models, floors, walls");
        element(Element::Vertex, Icon::Vertex, "Points", "5", "a click selects points of the selected mesh");
        element(Element::Edge, Icon::Edge, "Edges", "6", "a click selects edges of the selected mesh");
        element(Element::Face, Icon::Face, "Faces", "7", "a click selects faces of the selected mesh");

        section("Mesh");
        for (const Tool t :
             {Tool::Cut, Tool::DrawPolygon, Tool::Extrude, Tool::Paint, Tool::Eyedropper, Tool::Uv, Tool::Weld})
            tool(t);
        if (icon_button("delete", Icon::Delete, false, "Delete", "Del",
                        "the selected things, or the selected parts of the mesh")) {
            if (s.element != Element::Object && has_mesh) {
                if (const Result<void> done = mesh_action("delete"); !done) s.status = done.error();
            } else {
                (void)remove_keys(s.selection);
            }
        }
        next();

        section("Add");
        for (const Tool t : {Tool::AddQuad, Tool::AddBox, Tool::AddPlane, Tool::AddStairs, Tool::AddWallStrip}) tool(t);

        section("Collision");
        for (const Tool t : {Tool::CollisionFloor, Tool::FloorRamp, Tool::CollisionWall, Tool::Meet, Tool::WalkHere})
            tool(t);

        section("Snap");
        if (icon_button("snap grid", Icon::Grid, s.snap, "Snap to the grid", "",
                        "a move goes by the step of the grid; Ctrl held turns this round for the drag"))
            s.snap = !s.snap;
        next();
        if (icon_button("snap corners", Icon::Vertex, s.snap_vertex, "Snap to corners", "",
                        "the grabbed corner of what is moved lands on the corner under the pointer, of the mod's "
                        "meshes and of the game's own geometry; V held turns the three round for the drag"))
            s.snap_vertex = !s.snap_vertex;
        next();
        if (icon_button("snap edges", Icon::Edge, s.snap_edge, "Snap to edges", "",
                        "onto the edge under the pointer, or its middle"))
            s.snap_edge = !s.snap_edge;
        next();
        if (icon_button("snap surfaces", Icon::Face, s.snap_face, "Snap to surfaces", "",
                        "onto the surface under the pointer"))
            s.snap_face = !s.snap_face;
        next();

        section("View");
        tool(Tool::Measure);
        if (icon_button("grid", Icon::Grid, s.layers.grid, "Grid", "G",
                        "the grid of the snapping step at the height of the selection"))
            s.layers.grid = !s.layers.grid;
        next();
        if (icon_button("layers", Icon::Layers, false, "Layers", "",
                        "what is drawn over the picture, each kind by itself, and what the colours mean"))
            show_panel("mapedit.layers");
        next();
        if (icon_button("rooms", Icon::Layers, false, "Rooms", "PgUp / PgDn",
                        "the rooms of the map: fly to one, show one alone"))
            show_panel("mapedit.rooms");
        next();
        if (icon_button("help", Icon::Help, false, "Help", "F1", "every tool, key and colour")) s.help = true;
        next();
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void draw_status_bar() {
    State& s = state();
    if (!s.on) return;
    const float height = ImGui::GetFrameHeight() + 6.0f * ui_scale();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * ui_scale(), 3.0f * ui_scale()));
    // The bottom line of the window: docked panels end above it.
    if (ImGui::BeginViewportSideBar("##mapedit.status", ImGui::GetMainViewport(), ImGuiDir_Down, height, flags)) {
        // What the last action said takes the line for a few seconds, whichever panel is open; then the tool's hint.
        static std::string said;
        static double said_at = -100.0;
        if (s.status != said) {
            said = s.status;
            said_at = ImGui::GetTime();
            // The trail of what the editor did, to send along with a report of something going wrong.
            if (!said.empty()) SH_LOG("[MAPEDIT] status: %s", said.c_str());
        }
        if (!said.empty() && ImGui::GetTime() - said_at < 6.0) {
            ImGui::TextUnformatted(said.c_str());
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "%s", tool_hint().c_str());
        }
        const char* parts = s.element == Element::Vertex ? "points"
                            : s.element == Element::Edge ? "edges"
                            : s.element == Element::Face ? "faces"
                                                         : "things";
        const std::size_t count = s.element == Element::Vertex ? s.points.size()
                                  : s.element == Element::Edge ? s.edges.size()
                                  : s.element == Element::Face ? s.faces.size()
                                                               : s.selection.size();
        char right[200];
        const Pick& pick = last_pick();
        if (pick.hit) {
            std::snprintf(right, sizeof(right), "%zu %s selected  |  snap %s %.2f m  |  %.2f %.2f %.2f", count, parts,
                          s.snap ? "on" : "off", s.step, pick.point.x, pick.point.y, pick.point.z);
        } else {
            std::snprintf(right, sizeof(right), "%zu %s selected  |  snap %s %.2f m", count, parts,
                          s.snap ? "on" : "off", s.step);
        }
        if (!s.layers.models) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.3f, 1.0f), "  models hidden (Layers)");
        }
        const float width = ImGui::CalcTextSize(right).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 20.0f, ImGui::GetWindowWidth() - width - 12.0f * ui_scale()));
        ImGui::TextUnformatted(right);
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void draw_layers_panel() {
    State& s = state();
    Layers& l = s.layers;
    place_panel(0, 0.0f, 0.0f);
    ImGui::SeparatorText("The mod's things (what the colours mean)");
    ImGui::Checkbox("show models", &l.models);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The placed models of the mod. Hidden, they are not drawn, clicked or snapped to, so the\n"
            "floors, walls, zones and cameras under them are worked on; the Scene list still selects\n"
            "them. What a layer hides is never caught by a click in the picture.");
    layer("collision walls", &l.walls, kWallColor,
          "mod_collision.json walls: a line on the ground and a low band. Nobody walks through.\nThe selected wall is "
          "drawn to its true top.");
    layer("collision floors", &l.floors, kFloorColor,
          "mod_collision.json floors: where the player stands, and the foliage marks");
    layer("ceilings", &l.ceilings, kCeilingColor, "the ceiling height a floor's record gives");
    layer("rooms", &l.rooms, kRoomColor, "rooms.json: the rectangles the map screen and the events know as rooms");
    layer("weather zones", &l.weather_zones, Color{0.6f, 0.85f, 1.0f, 0.9f},
          "weather_zones.json: where the mod keeps the snow and the rain out or lets them fall, with the openings");
    layer("camera zones", &l.cameras, kCameraColor,
          "mod_cameras.json: where a fixed camera takes over, and where it stands");
    layer("selection bounds", &l.bounds, kSelected, "the box of every selected model");
    layer("mesh lines", &l.mesh_wire, kMeshColor, "the edges of the mesh being edited");
    layer("grid (G)", &l.grid, kGridColor,
          "the snapping step, fading with distance; every few lines a stronger one; the world's x axis red, z blue");
    ImGui::Checkbox("the grid stands under the selection", &l.grid_follows);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "At the lowest point of what is selected, or at the last point clicked when nothing is.\n"
            "Off: at the height below, wherever the selection is.");
    ImGui::SetNextItemWidth(90.0f * ui_scale());
    if (ImGui::InputDouble("grid height, m", &l.grid_y, 0.0, 0.0, "%.4f")) l.grid_follows = false;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("y of the grid's plane; up is negative (a floor 1.1 m up is -1.1)");
    if (ImGui::SmallButton("at the clicked point") && last_pick().hit) {
        l.grid_y = last_pick().point.y;
        l.grid_follows = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("at the selection's floor")) {
        bool known = false;
        for (const std::string& key : state().selection) {
            const Box box = world_box(key);
            if (!box.known) continue;
            l.grid_y = known ? std::max(l.grid_y, box.hi[1]) : box.hi[1];
            known = true;
        }
        if (known) l.grid_follows = false;
    }
    ImGui::SetNextItemWidth(90.0f * ui_scale());
    ImGui::SliderInt("a stronger line every", &l.grid_major, 2, 16);
    ImGui::Checkbox("overlays through walls", &l.through_walls);
    ImGui::SetNextItemWidth(190.0f * ui_scale());
    ImGui::Combo("handles at", &l.handles_at, "the middle of the box\0the model's origin\0the foot (bottom middle)\0");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Where the arrows, the rings and the size handle of a selection stand, and the point a turn\n"
            "or a sizing goes about. A model's origin can lie away from what it draws.");
    ImGui::Checkbox("show the 3D cursor", &l.show_cursor);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The cursor is a point put on purpose (Shift and the right mouse button on a surface):\n"
            "Mirror can go about it. Ordinary clicks and drags do not move it.");
    ImGui::Checkbox("an open mesh shows through itself", &l.mesh_through);
    ImGui::Checkbox("ask the name of a new mesh", &state().ask_names);
    ImGui::SetNextItemWidth(150.0f * ui_scale());
    ImGui::Combo("a mesh other copies draw", &state().shared_mesh_choice, "ask\0edit all the copies\0its own mesh\0");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Entering the faces of an object whose mesh other objects draw too (copies of one thing):\n"
            "ask each time, edit the shared mesh (all the copies change), or give the object a mesh\n"
            "of its own first.");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Off: a model made editable, combined or separated takes the suggested name at once.\n"
            "The name can be changed later: Selection or Mesh panel, \"rename\".");
    ImGui::SetNextItemWidth(190.0f * ui_scale());
    ImGui::Combo("show back faces", &l.back_faces, "no\0of the open mesh\0of every model\0");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Only here in the editor: polygons are drawn from behind too and can be clicked there.\n"
            "Nothing is saved. What the game shows is set per face: Shape, \"two sides\" / \"one side\".");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Off: the lines, points and faces of the mesh being edited that a surface hides are not drawn\n"
            "and not picked. On: all of them, as an x-ray.");
    ImGui::Checkbox("the saved view", &l.saved_view);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "The map's own objects as the game draws the saved files, in place of the document:\n"
            "what is edited and not saved does not show while this is on.");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Off: the grid, the collision, the rooms, the zones and the marks are hidden where a surface\n"
            "of the world stands before them, as in any 3D editor. On: everything is drawn over the\n"
            "picture, as it was.");
    ImGui::SameLine();
    ImGui::Checkbox("selected shows through", &l.xray);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("what is selected is drawn faintly where something hides it");
    ImGui::SetNextItemWidth(150.0f * ui_scale());
    ImGui::SliderFloat("opacity", &l.opacity, 0.1f, 1.0f, "%.2f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("how strongly the lines above are drawn over the picture");

    draw_pulse_options();

    ImGui::SeparatorText("What scripts react to");
    static constexpr struct {
        const char* label;
        const char* overlay;
        Color color;
        const char* tip;
    } kScript[] = {
        {"doors and warps",
         "map.doors",
         {1.0f, 0.55f, 0.1f, 1.0f},
         "door triggers, with a line to where one of this map leads"},
        {"event triggers",
         "map.events",
         {1.0f, 0.9f, 0.3f, 1.0f},
         "the map's events with their shape and handler; the mod's own are marked [mod]"},
        {"map points, arrivals",
         "map.points",
         {0.55f, 0.85f, 1.0f, 1.0f},
         "the map's points with the heading a door's arrival faces"},
        {"spawn points", "map.spawns", {1.0f, 0.3f, 0.3f, 1.0f}, "where the map's monsters and people start"},
        {"scripts: pickups, marks",
         "map.live",
         {0.85f, 0.4f, 1.0f, 1.0f},
         "pickups a script placed, places it marked with sh.world.mark, live characters"},
        {"camera zones of the map",
         "map.cameras",
         {0.45f, 0.6f, 1.0f, 1.0f},
         "the game's own camera zones and fixed cameras, and the mod's as the game runs them"},
        {"collision triggers", "map.collision", {0.7f, 0.7f, 0.7f, 1.0f}, "the boxes that switch pieces of collision"},
        {"rooms of the game",
         "map.rooms",
         {0.8f, 0.5f, 1.0f, 1.0f},
         "the game's rooms around the camera, with their numbers"},
        {"world objects of the map", "map.objects", {0.3f, 1.0f, 0.8f, 1.0f}, "the map's own placed objects"},
    };
    for (const auto& row : kScript) {
        legend_mark(row.color);
        overlay_switch(row.label, row.overlay, row.tip);
    }
    ImGui::SetNextItemWidth(150.0f * ui_scale());
    ImGui::SliderFloat("within, m", &l.marker_distance, 10.0f, 400.0f, "%.0f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("how far from the camera these marks are drawn");

    ImGui::SeparatorText("The game's own");
    legend_mark(kPieceColor);
    ImGui::Checkbox("pieces can be selected", &s.pick_game);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("a click may take a model the game's map is built of: to copy it, or to make a mesh of it");
    ViewerSettings& v = viewer();
    ImGui::Checkbox("collision of the game", &v.collision_view);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("the game's own floors and walls, drawn by the renderer");
    overlay_switch("cell bounds", "tools.cell_bounds", "the 40 m cells the map is built of");

    ImGui::SeparatorText("Picture");
    bool fog = !v.fog_off, dark = !v.full_bright, light = !v.flashlight_off;
    if (ImGui::Checkbox("fog", &fog)) v.fog_off = !fog;
    ImGui::SameLine();
    if (ImGui::Checkbox("darkness", &dark)) v.full_bright = !dark;
    ImGui::SameLine();
    if (ImGui::Checkbox("flashlight", &light)) v.flashlight_off = !light;
    ImGui::Checkbox("weather", &l.weather);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "the snow and rain of the map. They fall around the game's own camera, so from the free camera\nthey look "
            "like a clump in one place: hidden unless switched on here.");
    ImGui::SameLine();
    ImGui::Checkbox("wireframe", &v.wireframe);

    ImGui::SeparatorText("Scale");
    ImGui::Checkbox("player figure", &l.figure);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "the editor shows the map without its characters; this puts the player's model in,\nto judge the size of a "
            "door or a window by");
    ImGui::SameLine();
    ImGui::BeginDisabled(!l.figure || !last_pick().hit);
    if (ImGui::Button("stand it at the clicked point")) {
        const Vec3 at = last_pick().point;
        defer([at] { teleport_player(at.x, at.z); });
    }
    ImGui::EndDisabled();
}

void draw_help_panel() {
    place_panel(0, 0.0f, 0.0f);
    const auto row = [](const char* key, const char* what) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(key);
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", what);
    };
    const auto table = [](const char* id) {
        if (!ImGui::BeginTable(id, 2,
                               ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
            return false;
        ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, 150.0f * ui_scale());
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, 470.0f * ui_scale());
        return true;
    };
    ImGui::SeparatorText("View");
    if (table("view")) {
        row("right button held", "look around; W A S D fly, Q down, E up (only while it is held)");
        row("Alt + left drag", "orbit about the selection");
        row("wheel", "the flight speed");
        row("Shift", "with the right button held: the flight is fast");
        row("Ctrl, Alt", "never move the camera: they belong to the editing keys");
        row("F", "the selection into view (a click on a row of a list only selects)");
        row("PageDown / PageUp", "the next / the previous room");
        row("G", "the grid");
        row("F1", "this window");
        ImGui::EndTable();
    }
    ImGui::SeparatorText("Tools (the strip at the left)");
    if (table("tools")) {
        for (const ToolInfo& t : kTools)
            row((std::string(t.name) + (t.key[0] != '\0' ? std::string("  (") + t.key + ")" : std::string())).c_str(),
                t.hint);
        ImGui::EndTable();
    }
    ImGui::SeparatorText("Selecting and editing");
    if (table("edit")) {
        row("click", "select what is under the pointer; Shift adds, Ctrl takes away; a drag draws a rectangle");
        row("Tab / double click",
            "into the faces of the selected model and back: any model, the game's own too, is "
            "made an editable copy in its place by itself");
        row("5 6 7", "its points, edges, faces");
        row("A / L / +", "in a mesh: all, everything joined to the selection, one step wider");
        row("Delete", "the selected things or parts");
        row("M", "whole things: mirror left-right (Shift+M front-back, Alt+M up-down); in a mesh: merge the points");
        row("N", "in a mesh: turn the selected faces to their other side");
        row("Enter / Backspace / Esc", "a tool of several clicks: finish, take the last point back, drop them");
        row("Ctrl+A",
            "select everything of the mod on the map; in a list Shift+click takes a range, Ctrl+click one row");
        row("Ctrl+Z / Ctrl+Shift+Z", "undo and redo (of the mesh while in it, else of the map's things)");
        row("Ctrl+C / Ctrl+X / Ctrl+V / Ctrl+D",
            "copy, cut, paste at the clicked point, duplicate; in a mesh: the "
            "selected faces (a paste outside a mesh makes a new mesh)");
        row("Mesh panel", "separate (faces into their own mesh), crop to a box or by a plane; Scene panel: join");
        row("panels",
            "drag a title or a tab to the left, right or bottom edge to dock it, onto another panel for "
            "tabs, out to float; the layout is kept (Panels > Reset layout)");
        row("V held", "a drag: snapping to corners, edges and surfaces turned round (Ctrl: the grid's step)");
        row("a corner of the selection",
            "Move tool: drag it and it lands on the corner, edge or surface under the "
            "pointer, at exactly its coordinates");
        row("U", "move the picture: drag on a face slides it, Shift+drag turns, Ctrl+drag sizes, arrows a texel");
        row("Snapping (Map editor, Mesh)", "drop to the floor, line up, lay an edge on an edge, seams and gaps");
        row("Layers", "the grid's height, overlays through walls, the selected showing through");
        row("Ctrl+S", "save: backups first, then the mod's files, then the map reads them");
        ImGui::EndTable();
    }
    ImGui::SeparatorText("Colours");
    const auto colour = [](const Color& c, const char* what) {
        legend_mark(c);
        ImGui::TextUnformatted(what);
    };
    colour(kWallColor,
           "orange: a collision wall of the mod (a line on the ground with a low band; full height when selected)");
    colour(kFloorColor, "green: a collision floor of the mod, and foliage marks");
    colour(kCeilingColor, "teal: the ceiling over a floor");
    colour(kRoomColor, "purple: a room rectangle");
    colour(kCameraColor, "blue: a camera zone and its camera");
    colour(kSelected,
           "yellow, pulsing: what is selected, and its handles; a selected model's own surface pulses "
           "(View: the selected model pulses)");
    colour(kEventColor, "yellow: an event trigger (the mod's own has a box that can be moved)");
    colour({1.0f, 0.55f, 0.1f, 1.0f}, "orange poles and shapes: doors and warps, with their target");
    colour({0.55f, 0.85f, 1.0f, 1.0f}, "light blue arrows: map points and the way a door's arrival faces");
    colour({0.85f, 0.4f, 1.0f, 1.0f},
           "purple circles: places a script marked (sh.world.mark), its pickups, characters");
    colour({1.0f, 0.3f, 0.3f, 1.0f}, "red: spawn points");
    colour(kPieceColor, "light blue: a selected piece of the game's own map");
    colour(kMeshColor, "white: the edges of the mesh being edited; red, green, blue arrows: x, up, z");
    ImGui::TextDisabled("Each kind is switched in the Layers panel (Panels > Map editor > Layers).");
}

}  // namespace sh::tools::mapedit
