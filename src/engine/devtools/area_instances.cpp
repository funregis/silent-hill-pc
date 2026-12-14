// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/devtools/area_instances.h"

#include <cmath>
#include <cstring>
#include <string_view>

#include "formats/common/json.h"

namespace sh::devtools {

namespace {

constexpr std::uint32_t kGlbMagic = 0x46546C67;   // "glTF"
constexpr std::uint32_t kJsonChunk = 0x4E4F534A;  // "JSON"
constexpr double kPi = 3.14159265358979323846;

std::uint32_t u32(std::span<const std::uint8_t> b, std::size_t at) {
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + at, sizeof(v));
    return v;
}

}  // namespace

Result<AreaIndex> read_area_index(std::span<const std::uint8_t> glb) {
    using R = Result<AreaIndex>;
    if (glb.size() < 20 || u32(glb, 0) != kGlbMagic || u32(glb, 16) != kJsonChunk) return R::fail("not a glb file");
    const std::size_t length = u32(glb, 12);
    if (20 + length > glb.size()) return R::fail("a cut glb file");
    Result<json::Value> doc = json::parse(std::string_view(reinterpret_cast<const char*>(glb.data()) + 20, length));
    if (!doc) return R::fail(doc.error());
    const json::Value* nodes = doc.value().find("nodes");
    const json::Value* scenes = doc.value().find("scenes");
    if (nodes == nullptr || !nodes->is_array() || scenes == nullptr || !scenes->is_array() || scenes->array().empty())
        return R::fail("no scene");
    const json::Value* roots = scenes->array()[0].find("nodes");
    if (roots == nullptr || !roots->is_array()) return R::fail("no scene");
    const auto node = [nodes](const json::Value& index) -> const json::Value* {
        if (!index.is_integer() || index.integer() < 0 ||
            static_cast<std::size_t>(index.integer()) >= nodes->array().size())
            return nullptr;
        return &nodes->array()[static_cast<std::size_t>(index.integer())];
    };
    AreaIndex out;
    for (const json::Value& root_index : roots->array()) {
        const json::Value* root = node(root_index);
        const json::Value* name = root != nullptr ? root->find("name") : nullptr;
        const json::Value* extras = root != nullptr ? root->find("extras") : nullptr;
        const json::Value* cell_x = extras != nullptr ? extras->find("cell_x") : nullptr;
        const json::Value* cell_z = extras != nullptr ? extras->find("cell_z") : nullptr;
        const json::Value* children = root != nullptr ? root->find("children") : nullptr;
        // A root without a cell is a library of the area, which places nothing.
        if (name == nullptr || !name->is_string() || cell_x == nullptr || cell_z == nullptr) continue;
        out.cells.push_back({name->string(), static_cast<int>(cell_x->number()), static_cast<int>(cell_z->number())});
        if (children == nullptr || !children->is_array()) continue;
        for (const json::Value& child_index : children->array()) {
            const json::Value* child = node(child_index);
            const json::Value* model = child != nullptr ? child->find("name") : nullptr;
            if (model == nullptr || !model->is_string() || child->find("mesh") == nullptr) continue;
            double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            if (const json::Value* matrix = child->find("matrix");
                matrix != nullptr && matrix->is_array() && matrix->array().size() == 16)
                for (std::size_t i = 0; i < 16; ++i) m[i] = matrix->array()[i].number();
            AreaInstance inst;
            inst.cell = name->string();
            inst.model = model->string();
            // The file's frame is the game's turned half a turn about z.
            inst.position = {-m[12], -m[13], m[14]};
            inst.yaw = std::atan2(-m[8], m[0]) * 180.0 / kPi;
            inst.upright = std::abs(m[5] - 1.0) < 1e-3 && std::abs(m[1]) < 1e-3 && std::abs(m[4]) < 1e-3 &&
                           std::abs(m[0] * m[0] + m[8] * m[8] - 1.0) < 1e-2;
            out.instances.push_back(std::move(inst));
        }
    }
    return R::ok(std::move(out));
}

}  // namespace sh::devtools
