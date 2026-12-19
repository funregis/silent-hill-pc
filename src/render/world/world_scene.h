#pragma once

// The frame's world as the engine's scene renderer draws it (docs/RENDER.md section 6): the camera, the
// map light and fog from the atmosphere (sh::world::atmosphere()), the resident cells of the map, the world objects
// and the held item from the models of the converted glb files. Each drawn thing goes into the frame by order key
// (render/frame/frame.h), where the PS1 drawers put the same thing, so the effects and characters around it keep their
// order.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace sh::scene {
struct CellMesh;
}

namespace sh::world_scene {

// A model's frame in the world: Q12 rotation rows (model to world) and the world position (PS1 units).
struct Pose {
    std::int16_t m[3][3] = {};
    std::int32_t t[3] = {};
};

// Describes the frame's world: camera, light, the drawable cells (one scene entry in the farthest world slot) and
// their glow sprites. `shift` is the OT sort shift of the world drawers. False when the scene renderer is off.
bool draw_world(int shift);

// The map being entered uses the cells of area `cell_area` ("THR") and the global model library `library_stem`
// ("THR_GLB"; empty: none): their area files are read and parsed on workers while the map loads (scene.h
// prefetch_area_files), so the first frame that draws them does not.
void prefetch_map_files(std::string_view cell_area, std::string_view library_stem);
// The model files of the map's added world objects ("convert/models/X/Y.glb", "maps/areas/HU.glb"), read and parsed
// on workers (scene.h prefetch_model_files); a file that is not there is left to the draw's own report.
void prefetch_object_models(std::span<const std::string> files);

// A world object whose model the game found in its model library `library` (1 the item library BG_ITEM, 2 the map's
// global library, 3 + n the cell in resident slot n), drawn from the same model of the area file. False when not drawn.
bool draw_object(int library, std::string_view name, const Pose& pose, int shift);
// Whether LM slot `library`'s library has the world object's model (the game re-resolves a missing one).
bool has_object(int library, std::string_view name);

// The held item: the first model of `model_file` ("ITEM/HANDGUN.PLM") from its converted glb, at the hand's pose.
// A held model's own turn, scale and move before the hand's frame: rows of a 3x3 (model space, scale included) and a
// move in the model's units, both in the game's axes.
struct HeldPlacement {
    double rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    double t[3] = {0, 0, 0};
};
bool draw_held_item(std::string_view model_file, const Pose& pose, int shift, const HeldPlacement* placement = nullptr);

// A world object drawn from an item model file ("ITEM/UNQ46.TMD"): the first model of its converted glb at the
// pose, `scale` times its size, lit like any other world object.
bool draw_item_model(std::string_view model_file, const Pose& pose, double scale, int shift);

// A mesh held in memory drawn as a world object (the map editor's mesh being edited, before it is a file): `rot`
// is model to world, row-major, and may carry a scale; `trans` the place in world units (256 a metre).
bool draw_mesh(std::shared_ptr<const sh::scene::CellMesh> mesh, const double rot[9], const double trans[3], int shift);

// A world object drawn from another map's models (world_objects.json "map_model"). area_model_name: the name in the
// file of area `area` ("HP") of the model `model`, of the cell `cell` or, without one, of the first library in name
// order that has it; empty when the area has no such model. draw_area_model draws the model so named.
std::string area_model_name(std::string_view area, std::string_view cell, std::string_view model);
bool draw_area_model(std::string_view area, std::string_view area_model, const Pose& pose, double scale, int shift,
                     bool mirror = false);

}  // namespace sh::world_scene
