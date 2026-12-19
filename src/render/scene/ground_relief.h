#pragma once

// Ground relief (ground_relief, RENDER.md section 7.17): the floors of the map cut finely by the tessellation stages
// and pressed in by the relief of their own picture. Native Vulkan only; off draws exactly the plain path.
//
// A floor only ever sinks, by at most kGroundDepth, so nothing that stands on it (a foot, an item, a decal, a blob of
// shadow) goes under it; collision is untouched. Where a floor meets something else (a wall, a step, a gap) its edge
// stays where it was, and two floors that meet give their common edge one shape, so no edge opens.

#include "render/scene/area_cells.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace sh::scene {

// How deep the lowest texel lies, in view units (256 per metre), by the ground_relief setting: off, soft, strong. At
// most kWorldDepthBias + 2: the map is written that far behind its plane already.
inline constexpr std::array<float, 3> kGroundDepth = {0.0f, 5.0f, 10.0f};
// How much the lights see of the relief there, at least (scene.frag ReliefNormal; surface_relief may ask for more).
inline constexpr std::array<float, 3> kGroundShade = {0.0f, 0.7f, 1.3f};
inline constexpr float kGroundFadeStart = 1792.0f;  // the relief flattens out between these distances from the eye
inline constexpr float kGroundFadeEnd = 3072.0f;    // (7 m and 12 m)
inline constexpr float kGroundTargetPixels = 6.0f;  // the length of a cut edge on screen
inline constexpr float kGroundLeastPiece = 3.0f;    // and its least length (view units, about a texel)
inline constexpr float kGroundMaxEdge = 192.0f;     // a longer edge is halved first: a GPU cuts one in 64 at most
inline constexpr float kGroundEdge = 6.0f;          // the rim along an edge where the two sides are made to agree
inline constexpr float kGroundUpCos = 0.8f;         // a floor leans at most this far (cos 37 degrees)
inline constexpr float kGroundLeastArea = 131072.0f;  // a floor smaller than this is a table or a ledge (2 square m)

// How a picture's rectangle reads as heights: the share of the depth at a texel is
// amount * (1 - clamp(0.5 + (luminance - local mean) * gain, 0, 1)), the local mean taken over about 8 texels around
// it (scene_ground.tese), so a broad light patch such as a manhole lid stays level. `mean` and the contrast that sets
// `gain` and `amount` are the whole rectangle's.
struct PictureRelief {
    float mean = 0.5f;
    float gain = 0.0f;
    float amount = 0.0f;  // 0: a picture without contrast stays flat
    bool operator==(const PictureRelief&) const = default;
};
// `box`: the UV box as CellVertex::box_*; hi < lo = the whole picture.
PictureRelief picture_relief(const SceneTexture& picture, const std::array<float, 4>& box);

// Per floor triangle of the mesh, std430 GroundFace of scene_ground.glsl. Edge k runs from corner k to corner k + 1.
struct GroundFace {
    std::array<float, 4> box{};
    std::array<float, 4> relief{};                     // PictureRelief
    std::array<std::array<float, 4>, 3> edge_uv{};     // the neighbour's UV at corner k (xy) and at corner k + 1 (zw)
    std::array<std::array<float, 4>, 3> edge_box{};    // its box
    std::array<std::array<float, 4>, 3> edge_relief{};  // its PictureRelief, w: GroundEdge
    std::array<float, 4> level{};                      // per corner: the share of the depth it lies at
    std::array<float, 4> reach{};                      // per corner: the radius that level holds for (view units)
};
static_assert(sizeof(GroundFace) == 13 * 16);

enum class GroundEdge : int {
    Rim = 0,     // something else or nothing beyond it: stays where it was
    Same = 1,    // a floor with the same picture: the mean of both sides' heights
    Joined = 2,  // a floor with another picture: the line between its corners' levels
};

// A piece of a floor triangle, std430 GroundPatch: its corners as shares (v, w) of the triangle's corners 1 and 2.
struct GroundPatch {
    float face = 0;  // index into GroundMesh::faces
    float v0 = 0, w0 = 0, pad = 0;
    float v1 = 0, w1 = 0, v2 = 0, w2 = 0;
};
static_assert(sizeof(GroundPatch) == 32);

struct GroundMesh {
    std::vector<std::int32_t> face_of;       // per triangle of the input: index into `faces`, -1 = not a floor
    std::vector<GroundFace> faces;
    std::vector<GroundPatch> patches;        // in the order of the faces
    std::vector<std::uint32_t> first_patch;  // per face, and the end
};

struct GroundTriangle {
    std::array<std::uint32_t, 3> v{};
    int picture = -1;       // equal numbers: the same picture; below 0: never a floor (water, cut-outs)
    bool overlay = false;   // lies on another surface: no floor, and its edges count for nothing
};

// Finds the floors among `triangles` and cuts them. `relief` tells the relief of a triangle's picture.
GroundMesh ground_mesh(std::span<const CellVertex> vertices, std::span<const GroundTriangle> triangles,
                       const std::function<PictureRelief(std::size_t)>& relief);

}  // namespace sh::scene
