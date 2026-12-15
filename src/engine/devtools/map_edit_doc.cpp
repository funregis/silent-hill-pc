// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/devtools/map_edit_doc.h"

#include "engine/ids/ids.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>

namespace sh::devtools::mapedit {

namespace {

namespace fs = std::filesystem;
using json::Value;

constexpr const char* kFileNames[Document::kFiles] = {"world_objects.json", "mod_collision.json", "mod_cameras.json",
                                                      "rooms.json",         "hidden_pieces.json", "mod_events.json",
                                                      "weather_zones.json"};
constexpr const char* kLists[Document::kFiles] = {"objects", "solids", "cameras", "areas", "pieces", "events", "zones"};
constexpr const char* kIdKeys[Document::kFiles] = {"name", "id", "id", "name", "id", "id", "id"};
constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kInlineWidth = 110;
constexpr std::size_t kMaxSteps = 200;
constexpr std::size_t kMaxWallPoints = 64;    // of one wall of mod_collision.json
constexpr std::size_t kMaxFloorCorners = 32;  // of one floor's outline

double tidy(double v) {
    const double r = std::round(v * 10000.0) / 10000.0;
    return r == 0.0 ? 0.0 : r;
}

Value num(double v) { return Value::from_real(tidy(v)); }

Value pair_of(double a, double b) {
    Value pair = Value::empty_array();
    pair.array_mut() = {num(a), num(b)};
    return pair;
}

Value triple(const Vec3& v) {
    Value a = Value::empty_array();
    for (const double c : v) a.array_mut().push_back(num(c));
    return a;
}

double number_at(const Value* list, std::size_t i, double fallback = 0.0) {
    return list != nullptr && list->is_array() && i < list->array().size() && list->array()[i].is_number()
               ? list->array()[i].number()
               : fallback;
}

Vec3 triple_of(const Value* list) { return {number_at(list, 0), number_at(list, 1), number_at(list, 2)}; }

double member_number(const Value& record, std::string_view key, double fallback = 0.0) {
    const Value* v = record.find(key);
    return v != nullptr && v->is_number() ? v->number() : fallback;
}

std::string member_string(const Value& record, std::string_view key) {
    const Value* v = record.find(key);
    return v != nullptr && v->is_string() ? v->string() : std::string();
}

bool weather_kind(std::string_view kind) {
    return kind == "none" || kind == "snow" || kind == "rain" || kind == "weather";
}

// A flag name or a list of them, joined by spaces.
std::string flag_names(const Value* v) {
    if (v == nullptr) return {};
    if (v->is_string()) return v->string();
    std::string out;
    if (v->is_array())
        for (const Value& n : v->array())
            if (n.is_string()) out += (out.empty() ? "" : " ") + n.string();
    return out;
}

Kind kind_of(int file, const Value& record, bool* placed) {
    *placed = true;
    switch (file) {
        case 0:
            *placed = record.find("position") != nullptr;
            return Kind::Model;
        case 1:
            if (record.find("floor") != nullptr) return Kind::Floor;
            if (record.find("wall") != nullptr) return Kind::Wall;
            *placed = record.find("glow") != nullptr;
            return Kind::Foliage;
        case 2:
            return Kind::Camera;
        case 4:
            return Kind::Hidden;
        case 5:
            return Kind::Event;
        case 6:
            return Kind::Weather;
        default:
            return Kind::Room;
    }
}

ModelSource source_of(const Value& record) {
    ModelSource s;
    if (const Value* m = record.find("map_model"); m != nullptr && m->is_object()) {
        s.map = member_string(*m, "map");
        s.model = member_string(*m, "model");
        s.cell = member_string(*m, "cell");
        s.scale = member_number(*m, "scale", 1.0);
        const Value* mirror = m->find("mirror");
        s.mirror = mirror != nullptr && mirror->is_bool() && mirror->boolean();
    } else if (const Value* f = record.find("item_model"); f != nullptr && f->is_object()) {
        s.file = member_string(*f, "file");
        s.scale = member_number(*f, "scale", 1.0);
    } else {
        s.plain = member_string(record, "model");
    }
    return s;
}

// The two corners or the line of a record, and back. A camera zone and a room keep min and max apart, so their
// corners are put in order on the way back.
std::vector<Point> points_of(const Value& record, Kind kind) {
    std::vector<Point> out;
    switch (kind) {
        case Kind::Floor: {
            const Value* f = record.find("floor");
            out = {{number_at(f, 0), number_at(f, 1)}, {number_at(f, 2), number_at(f, 3)}};
            break;
        }
        case Kind::Wall:
            if (const Value* w = record.find("wall"); w != nullptr && w->is_array())
                for (const Value& p : w->array()) out.push_back({number_at(&p, 0), number_at(&p, 1)});
            break;
        case Kind::Camera:
            if (const Value* a = record.find("switch_area"); a != nullptr && a->is_array())
                out = {{number_at(a, 0), number_at(a, 2)}, {number_at(a, 1), number_at(a, 3)}};
            break;
        case Kind::Room:
            out = {{member_number(record, "min_x"), member_number(record, "min_z")},
                   {member_number(record, "max_x"), member_number(record, "max_z")}};
            break;
        case Kind::Weather:
            if (const Value* a = record.find("area"); a != nullptr && a->is_array())
                out = {{number_at(a, 0), number_at(a, 1)}, {number_at(a, 2), number_at(a, 3)}};
            break;
        default:
            break;
    }
    return out;
}

// A floor's outline ("outline": corners x, y, z), and the corners a floor without one has: its rectangle's, at
// the heights of its ramp.
std::vector<Vec3> outline_of(const Value& record) {
    std::vector<Vec3> out;
    if (const Value* o = record.find("outline"); o != nullptr && o->is_array())
        for (const Value& c : o->array()) out.push_back(triple_of(&c));
    return out;
}

std::vector<Vec3> corners_of_floor(const Value& record) {
    std::vector<Vec3> out = outline_of(record);
    if (!out.empty()) return out;
    const Value* f = record.find("floor");
    const Value* s = record.find("slope");
    const double x0 = number_at(f, 0), z0 = number_at(f, 1), x1 = number_at(f, 2), z1 = number_at(f, 3);
    const double y = member_number(record, "y"), sx = number_at(s, 0), sz = number_at(s, 1);
    return {{x0, y, z0},
            {x1, y + sx * (x1 - x0), z0},
            {x1, y + sx * (x1 - x0) + sz * (z1 - z0), z1},
            {x0, y + sz * (z1 - z0), z1}};
}

// The outline with the rectangle round it and the height the lists show (the corners' mean); a ramp's slope goes,
// the corners carry the heights.
void write_outline(Value& record, const std::vector<Vec3>& corners) {
    Value list = Value::empty_array();
    double lo[2] = {corners[0][0], corners[0][2]}, hi[2] = {corners[0][0], corners[0][2]}, y = 0.0;
    for (const Vec3& c : corners) {
        list.array_mut().push_back(triple(c));
        lo[0] = std::min(lo[0], c[0]), hi[0] = std::max(hi[0], c[0]);
        lo[1] = std::min(lo[1], c[2]), hi[1] = std::max(hi[1], c[2]);
        y += c[1] / static_cast<double>(corners.size());
    }
    record.set("outline", std::move(list));
    Value rect = Value::empty_array();
    for (const double v : {lo[0], lo[1], hi[0], hi[1]}) rect.array_mut().push_back(num(v));
    record.set("floor", std::move(rect));
    record.set("y", num(y));
    record.erase("slope");
    if (const Value* e = record.find("edges"); e != nullptr && (!e->is_array() || e->array().size() != corners.size()))
        record.erase("edges");
}

void write_points(Value& record, Kind kind, const std::vector<Point>& p) {
    const auto lo = [&p](int axis) { return std::min(p[0][axis], p[1][axis]); };
    const auto hi = [&p](int axis) { return std::max(p[0][axis], p[1][axis]); };
    Value list = Value::empty_array();
    switch (kind) {
        case Kind::Floor:
            for (const double v : {lo(0), lo(1), hi(0), hi(1)}) list.array_mut().push_back(num(v));
            record.set("floor", std::move(list));
            break;
        case Kind::Wall:
            for (const Point& q : p) {
                Value pair = Value::empty_array();
                pair.array_mut() = {num(q[0]), num(q[1])};
                list.array_mut().push_back(std::move(pair));
            }
            record.set("wall", std::move(list));
            break;
        case Kind::Camera:
            for (const double v : {lo(0), hi(0), lo(1), hi(1)}) list.array_mut().push_back(num(v));
            record.set("switch_area", std::move(list));
            break;
        case Kind::Room:
            record.set("min_x", num(lo(0)));
            record.set("max_x", num(hi(0)));
            record.set("min_z", num(lo(1)));
            record.set("max_z", num(hi(1)));
            break;
        case Kind::Weather:
            for (const double v : {lo(0), lo(1), hi(0), hi(1)}) list.array_mut().push_back(num(v));
            record.set("area", std::move(list));
            break;
        default:
            break;
    }
}

Point middle(const std::vector<Point>& p) {
    Point m{0, 0};
    if (p.empty()) return m;
    if (p.size() == 2) return {(p[0][0] + p[1][0]) * 0.5, (p[0][1] + p[1][1]) * 0.5};
    for (const Point& q : p) {
        m[0] += q[0];
        m[1] += q[1];
    }
    return {m[0] / static_cast<double>(p.size()), m[1] / static_cast<double>(p.size())};
}

// A point turned about the vertical through `pivot` as a world object's y rotation turns its model.
Point turned(const Point& p, const Point& pivot, double degrees) {
    const double s = std::sin(degrees * kPi / 180.0), c = std::cos(degrees * kPi / 180.0);
    const double x = p[0] - pivot[0], z = p[1] - pivot[1];
    return {c * x + s * z + pivot[0], -s * x + c * z + pivot[1]};
}

void write_inline(const Value& v, std::string& out) {
    if (v.is_array()) {
        out += '[';
        for (std::size_t i = 0; i < v.array().size(); ++i) {
            if (i != 0) out += ", ";
            write_inline(v.array()[i], out);
        }
        out += ']';
    } else if (v.is_object()) {
        out += '{';
        for (std::size_t i = 0; i < v.members().size(); ++i) {
            if (i != 0) out += ", ";
            out += json::quote(v.members()[i].first) + ": ";
            write_inline(v.members()[i].second, out);
        }
        out += '}';
    } else {
        out += json::write(v);
    }
}

void write_value(const Value& v, int depth, std::string& out) {
    const bool container = v.is_array() || v.is_object();
    if (container && depth > 0) {
        std::string flat;
        write_inline(v, flat);
        if (flat.size() + static_cast<std::size_t>(depth) * 2 <= kInlineWidth) {
            out += flat;
            return;
        }
    }
    if (!container) {
        out += json::write(v);
        return;
    }
    const std::size_t count = v.is_array() ? v.array().size() : v.members().size();
    out += v.is_array() ? '[' : '{';
    for (std::size_t i = 0; i < count; ++i) {
        out += i == 0 ? "\n" : ",\n";
        out.append(static_cast<std::size_t>(depth + 1) * 2, ' ');
        if (v.is_object()) {
            out += json::quote(v.members()[i].first) + ": ";
            write_value(v.members()[i].second, depth + 1, out);
        } else {
            write_value(v.array()[i], depth + 1, out);
        }
    }
    if (count != 0) {
        out += '\n';
        out.append(static_cast<std::size_t>(depth) * 2, ' ');
    }
    out += v.is_array() ? ']' : '}';
}

std::optional<std::string> read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

Result<void> write_text(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path part = fs::path(path).concat(".part");
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) return Result<void>::fail("cannot write " + part.generic_string());
    }
    fs::rename(part, path, ec);
    if (ec) return Result<void>::fail("cannot write " + path.generic_string() + ": " + ec.message());
    return Result<void>::ok();
}

bool plain_name(std::string_view name) {
    return !name.empty() && name.find('/') == std::string_view::npos && name.find('\\') == std::string_view::npos &&
           name.find("..") == std::string_view::npos;
}

Result<void> no_such(std::string_view key) { return Result<void>::fail("no such thing: " + std::string(key)); }

}  // namespace

const char* kind_name(Kind kind) {
    static constexpr const char* kNames[] = {"model",  "floor", "wall",   "foliage", "camera",
                                             "room",   "hidden", "event", "weather"};
    return kNames[static_cast<int>(kind)];
}

std::string write_pretty(const Value& value) {
    std::string out;
    write_value(value, 0, out);
    out += '\n';
    return out;
}

std::int32_t to_q12(double metres) { return static_cast<std::int32_t>(static_cast<float>(metres) * 4096.0f); }

double snapped(double value, double step) { return step > 0.0 ? std::round(value / step) * step : value; }

// At most four decimals, no exponent: what a person types into a script.
std::string plain_number(double v) {
    char text[40];
    std::snprintf(text, sizeof(text), "%.4f", tidy(v));
    std::string out = text;
    while (out.back() == '0') out.pop_back();
    if (out.back() == '.') out.pop_back();
    return out;
}

std::string point_json(const Vec3& m) {
    return "[" + plain_number(m[0]) + ", " + plain_number(m[1]) + ", " + plain_number(m[2]) + "]";
}

std::string point_lua(const Vec3& m) {
    return "{ x = " + std::to_string(to_q12(m[0])) + ", y = " + std::to_string(to_q12(m[1])) +
           ", z = " + std::to_string(to_q12(m[2])) + " } -- " + plain_number(m[0]) + ", " + plain_number(m[1]) + ", " +
           plain_number(m[2]) + " m";
}

// --- the document ---

std::string Document::relative(int index) const { return "maps/" + map_ + "/" + kFileNames[index]; }

Result<void> Document::open(const fs::path& mod_root, std::string mod_id, std::string map) {
    std::array<File, kFiles> files;
    for (int i = 0; i < kFiles; ++i) {
        const fs::path path = mod_root / "maps" / map / kFileNames[i];
        const std::optional<std::string> text = read_text(path);
        if (!text) continue;
        Result<Value> parsed = json::parse(*text);
        if (!parsed) return Result<void>::fail(path.generic_string() + ": " + parsed.error());
        if (!parsed.value().is_object()) return Result<void>::fail(path.generic_string() + ": not an object");
        const Value* list = parsed.value().find(kLists[i]);
        if (list != nullptr && !list->is_array())
            return Result<void>::fail(path.generic_string() + ": \"" + kLists[i] + "\" is not a list");
        files[static_cast<std::size_t>(i)].root = std::move(parsed.value());
        files[static_cast<std::size_t>(i)].on_disk = true;
    }
    root_ = mod_root;
    mod_id_ = std::move(mod_id);
    map_ = std::move(map);
    files_ = std::move(files);
    steps_.clear();
    at_ = 0;
    open_step_ = step_used_ = false;
    ++revision_;
    return Result<void>::ok();
}

std::vector<Value>& Document::list(int file) {
    File& f = files_[static_cast<std::size_t>(file)];
    if (!f.root) {
        f.root = Value::empty_object();
        if (file == 0) {
            f.root->set("format", Value::from_string("sh-map-world-objects"));
            f.root->set("version", Value::from_integer(2));
        }
    }
    Value* found = f.root->find_mut(kLists[file]);
    if (found == nullptr) found = &f.root->set(kLists[file], Value::empty_array());
    return found->array_mut();
}

const std::vector<Item>& Document::items() const {
    if (items_revision_ == revision_) return items_;
    items_.clear();
    for (int file = 0; file < kFiles; ++file) {
        const File& f = files_[static_cast<std::size_t>(file)];
        const Value* records = f.root ? f.root->find(kLists[file]) : nullptr;
        if (records == nullptr) continue;
        for (const Value& r : records->array()) {
            if (!r.is_object()) continue;
            bool placed = false;
            Item it;
            it.kind = kind_of(file, r, &placed);
            it.id = member_string(r, kIdKeys[file]);
            if (!placed || it.id.empty()) continue;
            it.key = std::string(kind_name(it.kind)) + ":" + it.id;
            it.points = points_of(r, it.kind);
            const Point mid = middle(it.points);
            switch (it.kind) {
                case Kind::Model:
                    it.position = triple_of(r.find("position"));
                    it.rotation = triple_of(r.find("rotation"));
                    it.source = source_of(r);
                    it.model_name = member_string(r, "model");
                    break;
                case Kind::Floor:
                    it.y = member_number(r, "y");
                    it.outline = outline_of(r);
                    if (const Value* e = r.find("edges"); e != nullptr && e->is_array())
                        for (const Value& kind : e->array())
                            it.edges.push_back(!kind.is_string()           ? 0
                                               : kind.string() == "drop"   ? 1
                                               : kind.string() == "closed" ? 2
                                                                           : 0);
                    it.edges.resize(it.outline.size(), 0);
                    if (const Value* s = r.find("slope")) it.slope = {number_at(s, 0), number_at(s, 1)};
                    it.number = static_cast<int>(member_number(r, "ground"));
                    if (const Value* c = r.find("ceiling"); c != nullptr && c->is_number()) it.ceiling = c->number();
                    it.position = {mid[0], it.y, mid[1]};
                    break;
                case Kind::Wall:
                    it.top = member_number(r, "top", -2.5);
                    it.position = {mid[0], it.top, mid[1]};
                    break;
                case Kind::Foliage:
                    it.position = triple_of(r.find("glow"));
                    it.number = static_cast<int>(member_number(r, "kind"));
                    break;
                case Kind::Camera:
                    it.detail = member_string(r, "kind");
                    it.has_place = r.find("position") != nullptr;
                    it.position = it.has_place ? triple_of(r.find("position")) : Vec3{mid[0], 0.0, mid[1]};
                    if (const Value* look = r.find("look_at")) it.look_at = triple_of(look);
                    it.story = member_string(r, "story");
                    if (const Value* road = r.find("road_area"); road != nullptr && road->is_array())
                        it.road = {number_at(road, 0), number_at(road, 1), number_at(road, 2), number_at(road, 3)};
                    for (const auto& [name, value] : r.members()) {
                        if (value.is_number()) it.numbers.emplace_back(name, value.number());
                        if (value.is_bool()) it.numbers.emplace_back(name, value.boolean() ? 1.0 : 0.0);
                    }
                    break;
                case Kind::Room:
                    it.number = static_cast<int>(member_number(r, "room"));
                    it.position = {mid[0], 0.0, mid[1]};
                    break;
                case Kind::Hidden:
                    it.detail = member_string(r, "piece");
                    break;
                case Kind::Weather: {
                    it.detail = member_string(r, "kind");
                    if (it.detail.empty()) it.detail = "none";
                    it.position = {mid[0], 0.0, mid[1]};
                    if (const Value* h = r.find("height"); h != nullptr && h->is_array())
                        it.height = Point{number_at(h, 0), number_at(h, 1)};
                    const Value* on = r.find("enabled");
                    it.enabled = on == nullptr || !on->is_bool() || on->boolean();
                    it.enabled_when = flag_names(r.find("enabled_when"));
                    it.disabled_when = flag_names(r.find("disabled_when"));
                    if (const Value* o = r.find("openings"); o != nullptr && o->is_array())
                        for (const Value& line : o->array()) {
                            if (!line.is_array() || line.array().size() != 2) continue;
                            it.openings.push_back({number_at(&line.array()[0], 0), number_at(&line.array()[0], 1),
                                                   number_at(&line.array()[1], 0), number_at(&line.array()[1], 1)});
                        }
                    break;
                }
                case Kind::Event:
                    it.has_place = r.find("x") != nullptr && r.find("z") != nullptr;
                    it.position = {member_number(r, "x"), 0.0, member_number(r, "z")};
                    it.number = static_cast<int>(member_number(r, "point", -1));
                    it.detail = member_string(r, "shape") + ", " + member_string(r, "trigger");
                    if (it.has_place) {
                        // A box of the event's own: its half sizes are quarters of a metre.
                        const double hx = member_number(r, "half_x_q2") * 0.25,
                                     hz = member_number(r, "half_z_q2") * 0.25;
                        if (hx > 0 && hz > 0)
                            it.points = {{it.position[0] - hx, it.position[2] - hz},
                                         {it.position[0] + hx, it.position[2] + hz}};
                    }
                    break;
            }
            items_.push_back(std::move(it));
        }
    }
    items_revision_ = revision_;
    return items_;
}

const Item* Document::find(std::string_view key) const {
    for (const Item& it : items())
        if (it.key == key) return &it;
    return nullptr;
}

std::vector<std::string> Document::patches() const {
    std::vector<std::string> out;
    const Value* records = files_[0].root ? files_[0].root->find(kLists[0]) : nullptr;
    if (records == nullptr) return out;
    for (const Value& r : records->array())
        if (r.is_object() && r.find("position") == nullptr) out.push_back(member_string(r, "name"));
    return out;
}

Value* Document::record(std::string_view key, Ref* ref) {
    const std::size_t colon = key.find(':');
    if (colon == std::string_view::npos) return nullptr;
    const std::string_view kind = key.substr(0, colon), id = key.substr(colon + 1);
    for (int file = 0; file < kFiles; ++file) {
        File& f = files_[static_cast<std::size_t>(file)];
        Value* records = f.root ? f.root->find_mut(kLists[file]) : nullptr;
        if (records == nullptr) continue;
        std::vector<Value>& rows = records->array_mut();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            bool placed = false;
            if (!rows[i].is_object() || member_string(rows[i], kIdKeys[file]) != id) continue;
            if (kind_name(kind_of(file, rows[i], &placed)) != kind || !placed) continue;
            if (ref != nullptr) *ref = {file, i};
            return &rows[i];
        }
    }
    return nullptr;
}

std::string Document::file_text(int index) const {
    if (index < 0 || index >= kFiles || !files_[static_cast<std::size_t>(index)].root) return {};
    return write_pretty(*files_[static_cast<std::size_t>(index)].root);
}

std::string Document::record_text(std::string_view key) const {
    const Value* r = const_cast<Document*>(this)->record(key);
    return r != nullptr ? write_pretty(*r) : std::string();
}

void Document::begin_group(std::string label) {
    end_group();
    begin(std::move(label));
    group_ = true;
}

void Document::end_group() {
    if (!group_) return;
    group_ = false;
    commit();
}

std::string Document::undo_label() const { return at_ > 0 ? steps_[at_ - 1].label : std::string(); }
std::string Document::redo_label() const { return at_ < steps_.size() ? steps_[at_].label : std::string(); }

void Document::begin(std::string label, int gesture) {
    if (group_) return;
    commit();
    open_step_ = true;
    step_used_ = false;
    pending_ = Step{};
    pending_.label = std::move(label);
    pending_.gesture = gesture;
}

void Document::commit() {
    if (!open_step_ || group_) return;
    open_step_ = false;
    if (!step_used_) return;
    for (int i = 0; i < kFiles; ++i)
        if (pending_.before[static_cast<std::size_t>(i)])
            pending_.after[static_cast<std::size_t>(i)] = files_[static_cast<std::size_t>(i)];
    // A drag: the step before it is the same gesture, which keeps its first state and takes this one's last.
    if (pending_.gesture != 0 && at_ > 0 && at_ == steps_.size() && steps_.back().gesture == pending_.gesture) {
        Step& last = steps_.back();
        for (std::size_t i = 0; i < kFiles; ++i) {
            if (!pending_.after[i]) continue;
            if (!last.before[i]) last.before[i] = pending_.before[i];
            last.after[i] = pending_.after[i];
        }
        return;
    }
    steps_.resize(at_);
    steps_.push_back(std::move(pending_));
    if (steps_.size() > kMaxSteps) steps_.erase(steps_.begin());
    at_ = steps_.size();
}

void Document::touch(int file) {
    const std::size_t i = static_cast<std::size_t>(file);
    if (!pending_.before[i]) pending_.before[i] = files_[i];
    step_used_ = true;
}

void Document::changed() { ++revision_; }

Result<void> Document::edit(std::string_view key, const char* label,
                            const std::function<Result<void>(Value&, Kind)>& fn) {
    const bool own_step = !open_step_;
    if (own_step) begin(label);
    Ref ref;
    Value* r = record(key, &ref);
    Result<void> done = no_such(key);
    if (r != nullptr) {
        touch(ref.file);
        bool placed = false;
        Value as_it_was = *r;
        done = fn(*r, kind_of(ref.file, *r, &placed));
        if (done) {
            files_[static_cast<std::size_t>(ref.file)].dirty = true;
        } else {
            *r = std::move(as_it_was);
        }
        changed();
    }
    if (own_step) commit();
    return done;
}

std::string Document::free_id(Kind kind, const std::string& base) const {
    std::set<std::string> taken;
    for (const Item& it : items())
        if (it.kind == kind || (kind != Kind::Model && it.kind != Kind::Model)) taken.insert(it.id);
    for (const std::string& p : patches()) taken.insert(p);
    for (int n = 1;; ++n) {
        const std::string id = base + "_" + std::to_string(n);
        if (taken.count(id) == 0) return id;
    }
}

std::string Document::model_name_for(const ModelSource& source) const {
    if (!source.plain.empty()) return source.plain;
    std::set<std::string> taken;
    for (const Item& it : items()) {
        if (it.kind != Kind::Model) continue;
        if (it.source == source) return it.model_name;
        taken.insert(it.model_name);
    }
    // A readable name no model of a map has, within the 8 characters of a model name: the last words of the file's
    // or the model's own name (the first ones are the mod's and the place's, the same for all), an underscore and a
    // number.
    std::string stem = !source.file.empty() ? source.file.substr(source.file.find_last_of('/') + 1) : source.model;
    if (const std::size_t dot = stem.find('.'); dot != std::string::npos) stem = stem.substr(0, dot);
    std::vector<std::string> words(1);
    for (const char c : stem) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            words.back() += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        } else if (!words.back().empty()) {
            words.emplace_back();
        }
    }
    if (words.back().empty()) words.pop_back();
    constexpr std::size_t kLetters = 6;
    std::string base;
    for (std::size_t i = words.size(); i-- > 0;) {
        if (base.size() >= 3 && base.size() + words[i].size() > kLetters) break;
        base = words[i] + base;
    }
    if (base.empty()) base = "MESH";
    for (int n = 1;; ++n) {
        const std::string tail = "_" + std::to_string(n);
        const std::string name = base.substr(0, std::min(base.size(), 8 - tail.size())) + tail;
        if (taken.count(name) == 0) return name;
    }
}

Result<std::string> Document::add_model(const ModelSource& source, const Vec3& position, const Vec3& rotation) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    if (source.plain.empty() && source.file.empty() && (source.map.empty() || source.model.empty()))
        return Result<std::string>::fail("a model needs a map and a model name, a glb file or a model of this map");
    std::string stem = !source.model.empty() ? source.model : !source.plain.empty() ? source.plain : source.file;
    if (const std::size_t slash = stem.find_last_of('/'); slash != std::string::npos) stem = stem.substr(slash + 1);
    if (const std::size_t dot = stem.find('.'); dot != std::string::npos) stem = stem.substr(0, dot);
    const std::string id = free_id(Kind::Model, "Ed_" + stem);
    const std::string model = model_name_for(source);
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(0);
    Value r = Value::empty_object();
    r.set("name", Value::from_string(id));
    r.set("model", Value::from_string(model));
    if (!source.file.empty()) {
        Value m = Value::empty_object();
        m.set("file", Value::from_string(source.file));
        m.set("scale", num(source.scale));
        r.set("item_model", std::move(m));
    } else if (source.plain.empty()) {
        Value m = Value::empty_object();
        m.set("map", Value::from_string(source.map));
        m.set("model", Value::from_string(source.model));
        if (!source.cell.empty()) m.set("cell", Value::from_string(source.cell));
        if (source.scale != 1.0) m.set("scale", num(source.scale));
        if (source.mirror) m.set("mirror", Value::from_bool(true));
        r.set("map_model", std::move(m));
    }
    r.set("position", triple(position));
    r.set("rotation", triple(rotation));
    list(0).push_back(std::move(r));
    files_[0].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("model:" + id);
}

Result<void> Document::set_model_file(std::string_view key, const std::string& file, bool keep_scale) {
    ModelSource source;
    source.file = file;
    const std::string model = model_name_for(source);
    return edit(key, "editable copy", [&](Value& r, Kind kind) {
        if (kind != Kind::Model) return Result<void>::fail("not a placed model");
        r.erase("map_model");
        const Value* was = r.find("item_model");
        const Value* scale = keep_scale && was != nullptr && was->is_object() ? was->find("scale") : nullptr;
        Value m = Value::empty_object();
        m.set("file", Value::from_string(file));
        m.set("scale", scale != nullptr && scale->is_number() ? num(scale->number()) : num(1.0));
        r.set("item_model", std::move(m));
        r.set("model", Value::from_string(model));
        return Result<void>::ok();
    });
}

Result<std::string> Document::add_floor(const Point& a, const Point& b, double y) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    const std::string id = free_id(Kind::Floor, mod_id_ + ":floor");
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(1);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    write_points(r, Kind::Floor, {a, b});
    r.set("y", num(y));
    list(1).push_back(std::move(r));
    files_[1].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("floor:" + id);
}

Result<std::string> Document::add_wall(const std::vector<Point>& line, double top, const std::string& name) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    if (line.size() < 2 || line.size() > kMaxWallPoints)
        return Result<std::string>::fail("a wall is a line of 2 to 64 points");
    if (!name.empty() && !ids::valid_id(mod_id_ + ":" + name))
        return Result<std::string>::fail("a name is small Latin letters, digits and _");
    const std::string id = free_id(Kind::Wall, mod_id_ + ":" + (name.empty() ? "wall" : name));
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(1);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    write_points(r, Kind::Wall, line);
    r.set("top", num(top));
    list(1).push_back(std::move(r));
    files_[1].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("wall:" + id);
}

Result<std::string> Document::add_foliage(const Vec3& point, int kind) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    const std::string id = free_id(Kind::Foliage, mod_id_ + ":foliage");
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(1);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    r.set("glow", triple(point));
    r.set("kind", Value::from_integer(kind));
    list(1).push_back(std::move(r));
    files_[1].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("foliage:" + id);
}

Result<std::string> Document::duplicate(std::string_view key, const Vec3& offset) {
    Ref ref;
    const Value* found = record(key, &ref);
    if (found == nullptr) return Result<std::string>::fail("no such thing: " + std::string(key));
    Value copy = *found;
    bool placed = false;
    const Kind kind = kind_of(ref.file, copy, &placed);
    std::string base = member_string(copy, kIdKeys[ref.file]);
    // "Name_3" gives "Name_4", not "Name_3_1".
    if (const std::size_t cut = base.find_last_of('_');
        cut != std::string::npos && cut + 1 < base.size() &&
        std::all_of(base.begin() + static_cast<std::ptrdiff_t>(cut) + 1, base.end(),
                    [](unsigned char c) { return std::isdigit(c) != 0; }))
        base.resize(cut);
    const std::string id = free_id(kind, base);
    const std::string new_key = std::string(kind_name(kind)) + ":" + id;
    const bool own_step = !open_step_;
    if (own_step) begin("duplicate " + std::string(key));
    touch(ref.file);
    copy.set(kIdKeys[ref.file], Value::from_string(id));
    list(ref.file).insert(list(ref.file).begin() + static_cast<std::ptrdiff_t>(ref.index) + 1, std::move(copy));
    files_[static_cast<std::size_t>(ref.file)].dirty = true;
    changed();
    Result<void> moved = translate(new_key, offset);
    if (own_step) commit();
    if (!moved) return Result<std::string>::fail(moved.error());
    return Result<std::string>::ok(new_key);
}

Result<void> Document::remove(std::string_view key) {
    Ref ref;
    if (record(key, &ref) == nullptr) return no_such(key);
    const bool own_step = !open_step_;
    if (own_step) begin("delete " + std::string(key));
    touch(ref.file);
    list(ref.file).erase(list(ref.file).begin() + static_cast<std::ptrdiff_t>(ref.index));
    files_[static_cast<std::size_t>(ref.file)].dirty = true;
    changed();
    if (own_step) commit();
    return Result<void>::ok();
}

Result<void> Document::translate(std::string_view key, const Vec3& d) {
    return edit(key, "move", [&d](Value& r, Kind kind) {
        const auto shift = [&r, &d](const char* member) {
            if (const Value* at = r.find(member)) {
                const Vec3 p = triple_of(at);
                r.set(member, triple({p[0] + d[0], p[1] + d[1], p[2] + d[2]}));
            }
        };
        std::vector<Point> points = points_of(r, kind);
        for (Point& p : points) p = {p[0] + d[0], p[1] + d[2]};
        if (!points.empty()) write_points(r, kind, points);
        switch (kind) {
            case Kind::Model:
                shift("position");
                break;
            case Kind::Floor:
                r.set("y", num(member_number(r, "y") + d[1]));
                if (std::vector<Vec3> o = outline_of(r); !o.empty()) {
                    for (Vec3& c : o) c = {c[0] + d[0], c[1] + d[1], c[2] + d[2]};
                    write_outline(r, o);
                }
                break;
            case Kind::Wall:
                r.set("top", num(member_number(r, "top", -2.5) + d[1]));
                break;
            case Kind::Foliage:
                shift("glow");
                break;
            case Kind::Camera:
                shift("position");
                shift("look_at");
                if (const Value* road = r.find("road_area"); road != nullptr && road->is_array()) {
                    Value moved = Value::empty_array();
                    for (std::size_t i = 0; i < 4; ++i)
                        moved.array_mut().push_back(num(number_at(road, i) + (i < 2 ? d[0] : d[2])));
                    r.set("road_area", std::move(moved));
                }
                break;
            case Kind::Weather:
                if (const Value* o = r.find("openings"); o != nullptr && o->is_array()) {
                    Value moved = *o;
                    for (Value& line : moved.array_mut())
                        if (line.is_array())
                            for (Value& end : line.array_mut())
                                end = pair_of(number_at(&end, 0) + d[0], number_at(&end, 1) + d[2]);
                    r.set("openings", std::move(moved));
                }
                break;
            case Kind::Room:
            case Kind::Hidden:
                break;
            case Kind::Event:
                if (r.find("x") == nullptr || r.find("z") == nullptr)
                    return Result<void>::fail(
                        "the event stands at a point of the map: give it \"x\" and \"z\" to move it");
                r.set("x", num(member_number(r, "x") + d[0]));
                r.set("z", num(member_number(r, "z") + d[2]));
                break;
        }
        return Result<void>::ok();
    });
}

Result<std::string> Document::add_camera(const Point& a, const Point& b, bool fixed, const Vec3& position,
                                         const Vec3& look_at) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    const std::string id = free_id(Kind::Camera, mod_id_ + (fixed ? ":camera" : ":camera_zone"));
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(2);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    r.set("kind", Value::from_string(fixed ? "fixed" : "zone"));
    write_points(r, Kind::Camera, {a, b});
    if (fixed) {
        r.set("position", triple(position));
        r.set("look_at", triple(look_at));
    } else {
        // The camera may travel over the zone itself, a little wider.
        Value road = Value::empty_array();
        for (const double v : {std::min(a[0], b[0]) - 2.0, std::max(a[0], b[0]) + 2.0, std::min(a[1], b[1]) - 2.0,
                               std::max(a[1], b[1]) + 2.0})
            road.array_mut().push_back(num(v));
        r.set("road_area", std::move(road));
    }
    list(2).push_back(std::move(r));
    files_[2].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("camera:" + id);
}

Result<std::string> Document::add_camera_record(const json::Value& record, const std::string& name) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    if (!record.is_object()) return Result<std::string>::fail("a camera zone is a record");
    const Value* area = record.find("switch_area");
    if (record.find("replaces") == nullptr && (area == nullptr || !area->is_array() || area->array().size() != 4))
        return Result<std::string>::fail("a camera zone needs \"switch_area\": [min x, max x, min z, max z]");
    if (!ids::valid_id(mod_id_ + ":" + (name.empty() ? "camera_zone" : name)))
        return Result<std::string>::fail("a name is small Latin letters, digits and _");
    // A name that is given is the zone's name as it stands, while it is free.
    std::string id = mod_id_ + ":" + name;
    if (name.empty() || find("camera:" + id) != nullptr || !name_is_free(id))
        id = free_id(Kind::Camera, mod_id_ + ":" + (name.empty() ? "camera_zone" : name));
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(2);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    if (record.find("kind") == nullptr) r.set("kind", Value::from_string("zone"));
    for (const auto& [key, value] : record.members())
        if (key != "id") r.set(key, value);
    list(2).push_back(std::move(r));
    files_[2].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("camera:" + id);
}

Result<void> Document::set_area(std::string_view key, std::string_view field, const std::array<double, 4>& box) {
    if (field != "road_area" && field != "switch_area") return Result<void>::fail("no such box of a camera zone");
    return edit(key, "set box", [field, &box](Value& r, Kind k) {
        if (k != Kind::Camera) return Result<void>::fail("not a camera zone");
        Value list = Value::empty_array();
        const double v[4] = {std::min(box[0], box[1]), std::max(box[0], box[1]), std::min(box[2], box[3]),
                             std::max(box[2], box[3])};
        for (const double c : v) list.array_mut().push_back(num(c));
        r.set(field, std::move(list));
        return Result<void>::ok();
    });
}

Result<void> Document::set_camera_kind(std::string_view key, const std::string& kind, const Vec3& position) {
    if (kind != "zone" && kind != "fixed" && kind != "off")
        return Result<void>::fail("a camera zone's kind is zone, fixed or off");
    return edit(key, "set kind", [&kind, &position](Value& r, Kind k) {
        if (k != Kind::Camera) return Result<void>::fail("not a camera zone");
        // The reader refuses a key the kind does not take, and with it the whole file.
        static constexpr std::string_view kOfZone[] = {"road_area",     "road_area_q4", "move_y",
                                                       "camera_move",   "road_max_y",   "road_max_y_q4",
                                                       "road_min_y",    "road_min_y_q4", "fix_angle_x",
                                                       "fix_angle_y"};
        static constexpr std::string_view kOfFixed[] = {"position", "look_at", "follow", "projection", "cut"};
        if (kind != "zone")
            for (const std::string_view gone : kOfZone) r.erase(gone);
        if (kind != "fixed") {
            const Value* cut = r.find("cut");
            if (kind == "zone" && cut != nullptr && cut->is_bool() && cut->boolean()) {
                const Value* flags = r.find("flags");
                const std::int64_t was = flags != nullptr && flags->is_number() ? flags->integer() : 0;
                r.set("flags", Value::from_integer(was | 6));
            }
            for (const std::string_view gone : kOfFixed) r.erase(gone);
        }
        if (kind == "off") {
            if (r.find("replaces") == nullptr)
                return Result<void>::fail("only a zone that replaces one of the map's can be \"off\"");
            static constexpr std::string_view kOfBoth[] = {"switch_area", "flags",          "area_size",
                                                           "road_type",   "watch_offset_y", "lens_flare"};
            for (const std::string_view gone : kOfBoth) r.erase(gone);
        }
        r.set("kind", Value::from_string(kind));
        if (kind == "fixed" && r.find("position") == nullptr) r.set("position", triple(position));
        return Result<void>::ok();
    });
}

Result<void> Document::set_text(std::string_view key, std::string_view field, const std::string& text) {
    static constexpr std::string_view kOpen[] = {"story", "description"};
    if (std::find(std::begin(kOpen), std::end(kOpen), field) == std::end(kOpen))
        return Result<void>::fail("\"" + std::string(field) + "\" is not a text of the record set here");
    return edit(key, "set", [field, &text](Value& r, Kind) {
        if (text.empty()) {
            r.erase(field);
        } else {
            r.set(field, Value::from_string(text));
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_switch(std::string_view key, std::string_view field, bool on) {
    return edit(key, "switch", [field, on](Value& r, Kind) {
        if (const Value* was = r.find(field); was != nullptr && !was->is_bool())
            return Result<void>::fail("that key does not hold a switch");
        r.set(field, Value::from_bool(on));
        return Result<void>::ok();
    });
}

Result<void> Document::erase_field(std::string_view key, std::string_view field) {
    static constexpr std::string_view kLocked[] = {"name", "id", "kind", "switch_area", "model"};
    if (std::find(std::begin(kLocked), std::end(kLocked), field) != std::end(kLocked))
        return Result<void>::fail("\"" + std::string(field) + "\" stays in the record");
    return edit(key, "clear", [field](Value& r, Kind) {
        r.erase(field);
        return Result<void>::ok();
    });
}

Result<std::string> Document::add_room(const Point& a, const Point& b, int number, const std::string& name) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    if (number < 1 || number > 255) return Result<std::string>::fail("a room number is 1..255");
    if (!name.empty())
        if (const Result<void> free = name_is_free(name); !free) return Result<std::string>::fail(free.error());
    std::string id = name.empty() ? free_id(Kind::Room, "room") : name;
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(3);
    Value r = Value::empty_object();
    r.set("name", Value::from_string(id));
    r.set("room", Value::from_integer(number));
    write_points(r, Kind::Room, {a, b});
    list(3).push_back(std::move(r));
    files_[3].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("room:" + id);
}

Result<void> Document::name_is_free(const std::string& name, std::string_view but) const {
    if (!ids::valid_id(name) || name.find(':') == std::string::npos)
        return Result<void>::fail("a name is \"<mod>:<name>\" in small Latin letters, digits and _");
    if (ids::namespace_of(name) != mod_id_)
        return Result<void>::fail("the name starts with the mod's own id: " + mod_id_ + ":");
    for (const Item& it : items())
        if (it.kind != Kind::Model && it.id == name && it.key != but)
            return Result<void>::fail("the map has a thing with that name already");
    for (const std::string& p : patches())
        if (p == name) return Result<void>::fail("the map has a thing with that name already");
    return Result<void>::ok();
}

Result<std::string> Document::add_weather(const Point& a, const Point& b, const std::string& id,
                                          const std::string& kind) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    if (!weather_kind(kind)) return Result<std::string>::fail("a zone's kind is none, snow, rain or weather");
    if (const Result<void> free = name_is_free(id); !free) return Result<std::string>::fail(free.error());
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(6);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    r.set("kind", Value::from_string(kind));
    write_points(r, Kind::Weather, {a, b});
    list(6).push_back(std::move(r));
    files_[6].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("weather:" + id);
}

Result<std::string> Document::rename(std::string_view key, const std::string& name) {
    const Item* it = find(key);
    if (it == nullptr) return Result<std::string>::fail(no_such(key).error());
    if (it->kind != Kind::Room && it->kind != Kind::Weather && it->kind != Kind::Floor && it->kind != Kind::Wall &&
        it->kind != Kind::Camera)
        return Result<std::string>::fail(
            "only a room area, a weather zone, a camera zone, a floor or a wall is renamed here");
    if (it->id == name) return Result<std::string>::ok(std::string(key));
    if (const Result<void> free = name_is_free(name, key); !free) return Result<std::string>::fail(free.error());
    const Kind kind = it->kind;
    const Result<void> done = edit(key, "rename", [&name](Value& r, Kind k) {
        r.set(k == Kind::Room ? "name" : "id", Value::from_string(name));
        return Result<void>::ok();
    });
    if (!done) return Result<std::string>::fail(done.error());
    return Result<std::string>::ok(std::string(kind_name(kind)) + ":" + name);
}

Result<void> Document::set_weather_kind(std::string_view key, const std::string& kind) {
    if (!weather_kind(kind)) return Result<void>::fail("a zone's kind is none, snow, rain or weather");
    return edit(key, "set kind", [&kind](Value& r, Kind k) {
        if (k != Kind::Weather) return Result<void>::fail("not a weather zone");
        r.set("kind", Value::from_string(kind));
        return Result<void>::ok();
    });
}

Result<void> Document::set_weather_height(std::string_view key, const std::optional<Point>& top_bottom) {
    if (top_bottom && (*top_bottom)[0] >= (*top_bottom)[1])
        return Result<void>::fail("the top is above the bottom (y grows down: top < bottom)");
    return edit(key, "set height", [&top_bottom](Value& r, Kind k) {
        if (k != Kind::Weather) return Result<void>::fail("not a weather zone");
        if (top_bottom) {
            r.set("height", pair_of((*top_bottom)[0], (*top_bottom)[1]));
        } else {
            r.erase("height");
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_weather_enabled(std::string_view key, bool enabled) {
    return edit(key, "switch", [enabled](Value& r, Kind k) {
        if (k != Kind::Weather) return Result<void>::fail("not a weather zone");
        if (enabled) {
            r.erase("enabled");
        } else {
            r.set("enabled", Value::from_bool(false));
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_weather_flags(std::string_view key, std::string_view field, const std::string& names) {
    if (field != "enabled_when" && field != "disabled_when") return Result<void>::fail("no such key of a zone");
    std::vector<std::string> list;
    std::istringstream in(names);
    for (std::string name; in >> name;) {
        if (!ids::valid_id(name)) return Result<void>::fail("'" + name + "' is not a flag name");
        list.push_back(name);
    }
    return edit(key, "set flags", [&list, field](Value& r, Kind k) {
        if (k != Kind::Weather) return Result<void>::fail("not a weather zone");
        if (list.empty()) {
            r.erase(field);
        } else if (list.size() == 1) {
            r.set(field, Value::from_string(list[0]));
        } else {
            Value names = Value::empty_array();
            for (const std::string& n : list) names.array_mut().push_back(Value::from_string(n));
            r.set(field, std::move(names));
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_openings(std::string_view key, const std::vector<std::array<double, 4>>& lines) {
    if (lines.size() > 64) return Result<void>::fail("a zone has 64 openings at most");
    return edit(key, "openings", [&lines](Value& r, Kind k) {
        if (k != Kind::Weather) return Result<void>::fail("not a weather zone");
        if (lines.empty()) {
            r.erase("openings");
            return Result<void>::ok();
        }
        Value list = Value::empty_array();
        for (const std::array<double, 4>& q : lines) {
            Value line = Value::empty_array();
            line.array_mut() = {pair_of(q[0], q[1]), pair_of(q[2], q[3])};
            list.array_mut().push_back(std::move(line));
        }
        r.set("openings", std::move(list));
        return Result<void>::ok();
    });
}

Result<std::string> Document::add_event(const Point& at, double half) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    const std::string id = free_id(Kind::Event, mod_id_ + ":event");
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(5);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    r.set("x", num(at[0]));
    r.set("z", num(at[1]));
    r.set("shape", Value::from_string("box"));
    const int quarters = std::clamp(static_cast<int>(std::lround(half * 4.0)), 1, 255);
    r.set("half_x_q2", Value::from_integer(quarters));
    r.set("half_z_q2", Value::from_integer(quarters));
    r.set("trigger", Value::from_string("action"));
    list(5).push_back(std::move(r));
    files_[5].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("event:" + id);
}

Result<std::string> Document::add_hidden(const std::string& piece) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    for (const Item& it : items())
        if (it.kind == Kind::Hidden && it.detail == piece) return Result<std::string>::ok(it.key);
    std::string base = piece.substr(piece.find('/') + 1);
    base = base.substr(0, base.find('#'));
    for (char& ch : base) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const std::string id = free_id(Kind::Hidden, mod_id_ + ":hide_" + base);
    const bool own_step = !open_step_;
    if (own_step) begin("hide " + piece);
    touch(4);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    r.set("piece", Value::from_string(piece));
    list(4).push_back(std::move(r));
    files_[4].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("hidden:" + id);
}

Result<void> Document::set_triple(std::string_view key, std::string_view field, const Vec3& value) {
    return edit(key, "set", [&](Value& r, Kind) {
        r.set(std::string(field), triple(value));
        return Result<void>::ok();
    });
}

std::string Document::generated_by(int file) const {
    const File& f = files_[static_cast<std::size_t>(file)];
    return f.root ? member_string(*f.root, "generated_by") : std::string();
}

void Document::detach_generated(int file) {
    File& f = files_[static_cast<std::size_t>(file)];
    if (!f.root || f.root->find("generated_by") == nullptr) return;
    const bool own_step = !open_step_;
    if (own_step) begin(std::string("detach ") + kFileNames[file] + " from its generator");
    touch(file);
    f.root->erase("generated_by");
    f.dirty = true;
    changed();
    if (own_step) commit();
}

Result<void> Document::set_position(std::string_view key, const Vec3& position) {
    const Item* it = find(key);
    if (it == nullptr) return no_such(key);
    const Vec3 at = it->position;
    return translate(key, {position[0] - at[0], position[1] - at[1], position[2] - at[2]});
}

Result<void> Document::set_rotation(std::string_view key, const Vec3& degrees) {
    return edit(key, "rotate", [&degrees](Value& r, Kind kind) {
        if (kind != Kind::Model) return Result<void>::fail("only a placed model has a rotation");
        r.set("rotation", triple(degrees));
        return Result<void>::ok();
    });
}

Result<void> Document::rotate_y(std::string_view key, double pivot_x, double pivot_z, double degrees) {
    const Point pivot{pivot_x, pivot_z};
    return edit(key, "rotate", [&pivot, degrees](Value& r, Kind kind) {
        const auto turn = [&r, &pivot, degrees](const char* member) {
            if (const Value* at = r.find(member)) {
                const Vec3 p = triple_of(at);
                const Point q = turned({p[0], p[2]}, pivot, degrees);
                r.set(member, triple({q[0], p[1], q[1]}));
            }
        };
        if (kind == Kind::Floor) {
            // A floor turned is no rectangle of the axes any more: it becomes an outline of its corners.
            std::vector<Vec3> o = corners_of_floor(r);
            for (Vec3& c : o) {
                const Point q = turned({c[0], c[2]}, pivot, degrees);
                c = {q[0], c[1], q[1]};
            }
            write_outline(r, o);
            return Result<void>::ok();
        }
        std::vector<Point> points = points_of(r, kind);
        for (Point& p : points) p = turned(p, pivot, degrees);
        if (!points.empty()) write_points(r, kind, points);
        if (kind == Kind::Model) {
            turn("position");
            Vec3 rot = triple_of(r.find("rotation"));
            rot[1] = std::remainder(rot[1] + degrees, 360.0);
            r.set("rotation", triple(rot));
        } else if (kind == Kind::Foliage) {
            turn("glow");
        } else if (kind == Kind::Camera) {
            turn("position");
            turn("look_at");
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_scale(std::string_view key, double value) {
    if (!(value > 0.0)) return Result<void>::fail("a scale is above 0");
    Ref ref;
    const Value* found = record(key, &ref);
    if (found == nullptr) return no_such(key);
    ModelSource wanted = source_of(*found);
    if (ref.file != 0 || !wanted.plain.empty())
        return Result<void>::fail("only a model of a map or of a mod's file has a scale");
    wanted.scale = tidy(value);
    // The mesh is registered under the record's "model" with its scale: another scale is another name, shared with
    // the records that already draw the same mesh at that scale.
    const std::string own = member_string(*found, "model");
    int sharing = 0;
    for (const Item& it : items()) sharing += it.kind == Kind::Model && it.model_name == own ? 1 : 0;
    const std::string id = member_string(*found, "name");
    std::string name = own;
    bool reuse = false;
    for (const Item& it : items())
        if (it.kind == Kind::Model && it.id != id && it.source == wanted) {
            name = it.model_name;
            reuse = true;
        }
    if (!reuse && sharing > 1) {
        ModelSource fresh = wanted;
        fresh.scale = -1.0;  // matches no record: a new name
        name = model_name_for(fresh);
    }
    return edit(key, "scale", [&wanted, &name](Value& r, Kind) {
        Value* m = r.find_mut(wanted.file.empty() ? "map_model" : "item_model");
        if (wanted.scale == 1.0 && wanted.file.empty()) {
            m->erase("scale");
        } else {
            m->set("scale", num(wanted.scale));
        }
        r.set("model", Value::from_string(name));
        return Result<void>::ok();
    });
}

Result<void> Document::scale(std::string_view key, double factor, const Point& pivot) {
    if (!(factor > 0.0)) return Result<void>::fail("a scale is above 0");
    const Item* it = find(key);
    if (it == nullptr) return no_such(key);
    if (it->kind == Kind::Model) return set_scale(key, it->source.scale * factor);
    return edit(key, "scale", [factor, &pivot](Value& r, Kind kind) {
        std::vector<Point> points = points_of(r, kind);
        if (points.empty()) return Result<void>::fail("nothing to scale");
        for (Point& p : points) p = {pivot[0] + (p[0] - pivot[0]) * factor, pivot[1] + (p[1] - pivot[1]) * factor};
        write_points(r, kind, points);
        if (std::vector<Vec3> o = kind == Kind::Floor ? outline_of(r) : std::vector<Vec3>{}; !o.empty()) {
            for (Vec3& c : o) c = {pivot[0] + (c[0] - pivot[0]) * factor, c[1], pivot[1] + (c[2] - pivot[1]) * factor};
            write_outline(r, o);
        }
        return Result<void>::ok();
    });
}

Result<void> Document::mirror_x(std::string_view key, double pivot_x) { return mirror(key, 0, pivot_x, false); }

Result<void> Document::mirror(std::string_view key, int axis, double pivot, bool mesh_flipped) {
    if (axis < 0 || axis > 2) return Result<void>::fail("a mirror is across x (0), y (1) or z (2)");
    Ref ref;
    const Value* found = record(key, &ref);
    if (found == nullptr) return no_such(key);
    std::string name;
    bool toggles = false;
    if (ref.file == 0) {
        ModelSource wanted = source_of(*found);
        toggles = !wanted.map.empty();
        if (!toggles && !mesh_flipped)
            return Result<void>::fail("only a model of a map can be mirrored (\"map_model\")");
        if (toggles && axis == 1)
            return Result<void>::fail("a model of a map is mirrored across x or z; up-down needs an editable mesh");
    }
    if (toggles) {
        ModelSource wanted = source_of(*found);
        wanted.mirror = !wanted.mirror;
        const std::string id = member_string(*found, "name"), own = member_string(*found, "model");
        int sharing = 0;
        bool reuse = false;
        for (const Item& it : items()) {
            if (it.kind != Kind::Model) continue;
            sharing += it.model_name == own ? 1 : 0;
            if (it.id != id && it.source == wanted) {
                name = it.model_name;
                reuse = true;
            }
        }
        if (!reuse) {
            ModelSource fresh = wanted;
            fresh.scale = -1.0;
            name = sharing > 1 ? model_name_for(fresh) : own;
        }
    }
    const std::size_t k = static_cast<std::size_t>(axis);
    return edit(key, "mirror", [pivot, k, toggles, &name](Value& r, Kind kind) {
        const auto flip = [&r, pivot, k](const char* member) {
            if (const Value* at = r.find(member)) {
                Vec3 p = triple_of(at);
                p[k] = 2.0 * pivot - p[k];
                r.set(member, triple(p));
            }
        };
        const auto flip_number = [&r, pivot](const char* member, double fallback) {
            r.set(member, num(2.0 * pivot - member_number(r, member, fallback)));
        };
        if (k != 1) {
            std::vector<Point> points = points_of(r, kind);
            for (Point& p : points) p[k / 2] = 2.0 * pivot - p[k / 2];
            if (!points.empty()) write_points(r, kind, points);
        }
        switch (kind) {
            case Kind::Model: {
                flip("position");
                // The model's own x is what is flipped (the key "mirror", or the points of an editable mesh); the
                // rotation that makes that the world's mirror, for the matrix Ry Rx Rz. Each is its own inverse.
                const Vec3 rot = triple_of(r.find("rotation"));
                r.set("rotation", triple(k == 0   ? Vec3{rot[0], -rot[1], -rot[2]}
                                         : k == 2 ? Vec3{rot[0], -rot[1] - 180.0, -rot[2]}
                                                  : Vec3{-rot[0], rot[1], -rot[2]}));
                if (toggles) {
                    Value* m = r.find_mut("map_model");
                    const Value* was = m->find("mirror");
                    if (was != nullptr && was->is_bool() && was->boolean()) {
                        m->erase("mirror");
                    } else {
                        m->set("mirror", Value::from_bool(true));
                    }
                    r.set("model", Value::from_string(name));
                }
                break;
            }
            case Kind::Floor:
                if (k == 1) flip_number("y", 0.0);
                if (std::vector<Vec3> o = outline_of(r); !o.empty()) {
                    for (Vec3& c : o) c[static_cast<std::size_t>(k)] = 2.0 * pivot - c[static_cast<std::size_t>(k)];
                    write_outline(r, o);
                }
                break;
            case Kind::Wall:
                if (k == 1) return Result<void>::fail("a wall has no up-down mirror");
                break;
            case Kind::Foliage:
                flip("glow");
                break;
            case Kind::Camera:
                flip("position");
                flip("look_at");
                if (const Value* road = r.find("road_area"); k != 1 && road != nullptr && road->is_array()) {
                    // min_x, max_x, min_z, max_z as translate moves them.
                    double v[4] = {number_at(road, 0), number_at(road, 1), number_at(road, 2), number_at(road, 3)};
                    const std::size_t a = k == 0 ? 0 : 2;
                    const double lo = 2.0 * pivot - v[a + 1], hi = 2.0 * pivot - v[a];
                    v[a] = lo;
                    v[a + 1] = hi;
                    Value moved = Value::empty_array();
                    for (const double n : v) moved.array_mut().push_back(num(n));
                    r.set("road_area", std::move(moved));
                }
                // The way a fixed-angle zone's shot looks (1/256 turns, 0 along +z) is mirrored with it.
                if (const Value* yaw = r.find("fix_angle_y"); k != 1 && yaw != nullptr && yaw->is_number()) {
                    const auto turn = static_cast<int>(yaw->number());
                    const int mirrored = k == 0 ? -turn : 128 - turn;
                    r.set("fix_angle_y", Value::from_integer(static_cast<std::int8_t>(mirrored & 0xFF)));
                }
                break;
            case Kind::Event:
                if (k == 0 && r.find("x") != nullptr) flip_number("x", 0.0);
                if (k == 2 && r.find("z") != nullptr) flip_number("z", 0.0);
                break;
            default:
                break;
        }
        return Result<void>::ok();
    });
}

namespace {
// A ramp whose rectangle changed stays the same plane: its height is told at the corner of the least x and z.
void keep_ramp(Value& r, Kind kind, const std::vector<Point>& before) {
    const Value* slope = kind == Kind::Floor ? r.find("slope") : nullptr;
    if (slope == nullptr || before.size() != 2) return;
    const std::vector<Point> now = points_of(r, kind);
    const double dx = std::min(now[0][0], now[1][0]) - std::min(before[0][0], before[1][0]);
    const double dz = std::min(now[0][1], now[1][1]) - std::min(before[0][1], before[1][1]);
    r.set("y", num(member_number(r, "y") + number_at(slope, 0) * dx + number_at(slope, 1) * dz));
}
}  // namespace

Result<std::string> Document::add_floor_outline(const std::vector<Vec3>& corners, const std::string& name) {
    if (!is_open()) return Result<std::string>::fail("no document is open");
    if (corners.size() < 3 || corners.size() > kMaxFloorCorners)
        return Result<std::string>::fail("a floor has 3 to 32 corners");
    if (!name.empty() && !ids::valid_id(mod_id_ + ":" + name))
        return Result<std::string>::fail("a name is small Latin letters, digits and _");
    const std::string id = free_id(Kind::Floor, mod_id_ + ":" + (name.empty() ? "floor" : name));
    const bool own_step = !open_step_;
    if (own_step) begin("add " + id);
    touch(1);
    Value r = Value::empty_object();
    r.set("id", Value::from_string(id));
    write_outline(r, corners);
    list(1).push_back(std::move(r));
    files_[1].dirty = true;
    changed();
    if (own_step) commit();
    return Result<std::string>::ok("floor:" + id);
}

Result<void> Document::set_outline(std::string_view key, const std::vector<Vec3>& corners,
                                   const std::vector<int>& edges, const char* label) {
    if (corners.size() < 3 || corners.size() > kMaxFloorCorners)
        return Result<void>::fail("a floor has 3 to 32 corners");
    return edit(key, label, [&corners, &edges](Value& r, Kind kind) {
        if (kind != Kind::Floor) return Result<void>::fail("only a floor has an outline");
        r.erase("edges");
        write_outline(r, corners);
        if (std::any_of(edges.begin(), edges.end(), [](int e) { return e != 0; }) && edges.size() == corners.size()) {
            Value list = Value::empty_array();
            for (const int e : edges)
                list.array_mut().push_back(Value::from_string(e == 1 ? "drop" : e == 2 ? "closed" : "step"));
            r.set("edges", std::move(list));
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_ramp(std::string_view key, double y, const Point& slope) {
    return edit(key, "set", [y, &slope](Value& r, Kind kind) {
        if (kind != Kind::Floor) return Result<void>::fail("only a floor is a ramp");
        r.set("y", num(y));
        if (std::abs(slope[0]) < 1e-9 && std::abs(slope[1]) < 1e-9) {
            r.erase("slope");
        } else {
            Value pair = Value::empty_array();
            pair.array_mut() = {num(slope[0]), num(slope[1])};
            r.set("slope", std::move(pair));
        }
        return Result<void>::ok();
    });
}

Result<void> Document::set_point(std::string_view key, int index, const Point& to) {
    return edit(key, "move point", [index, &to](Value& r, Kind kind) {
        if (kind == Kind::Floor && r.find("outline") != nullptr)
            return Result<void>::fail("this floor is shaped by its corners (the Floor panel)");
        std::vector<Point> points = points_of(r, kind);
        if (index < 0 || static_cast<std::size_t>(index) >= points.size()) return Result<void>::fail("no such point");
        const std::vector<Point> before = points;
        points[static_cast<std::size_t>(index)] = to;
        write_points(r, kind, points);
        keep_ramp(r, kind, before);
        return Result<void>::ok();
    });
}

Result<void> Document::set_points(std::string_view key, const std::vector<Point>& to) {
    return edit(key, "move points", [&to](Value& r, Kind kind) {
        if (kind == Kind::Floor && r.find("outline") != nullptr)
            return Result<void>::fail("this floor is shaped by its corners (the Floor panel)");
        const std::size_t have = points_of(r, kind).size();
        if (have == 0) return Result<void>::fail("that thing has no points");
        if (kind == Kind::Wall ? to.size() < 2 || to.size() > kMaxWallPoints : to.size() != have)
            return Result<void>::fail("the wrong number of points");
        const std::vector<Point> before = points_of(r, kind);
        write_points(r, kind, to);
        keep_ramp(r, kind, before);
        return Result<void>::ok();
    });
}

Result<void> Document::insert_point(std::string_view key, int after, const Point& at) {
    return edit(key, "add point", [after, &at](Value& r, Kind kind) {
        if (kind != Kind::Wall) return Result<void>::fail("only a wall takes more points");
        std::vector<Point> points = points_of(r, kind);
        if (after < -1 || after >= static_cast<int>(points.size())) return Result<void>::fail("no such point");
        if (points.size() >= kMaxWallPoints) return Result<void>::fail("a wall has at most 64 points");
        points.insert(points.begin() + after + 1, at);
        write_points(r, kind, points);
        return Result<void>::ok();
    });
}

Result<void> Document::remove_point(std::string_view key, int index) {
    return edit(key, "delete point", [index](Value& r, Kind kind) {
        if (kind != Kind::Wall) return Result<void>::fail("only a wall's points can be deleted");
        std::vector<Point> points = points_of(r, kind);
        if (index < 0 || static_cast<std::size_t>(index) >= points.size()) return Result<void>::fail("no such point");
        if (points.size() <= 2) return Result<void>::fail("a wall keeps at least 2 points");
        points.erase(points.begin() + index);
        write_points(r, kind, points);
        return Result<void>::ok();
    });
}

Result<void> Document::set_number(std::string_view key, std::string_view field, double value) {
    static constexpr std::string_view kWhole[] = {"room",        "ground",      "kind",        "flags",
                                                  "road_type",   "projection",  "area_size",   "move_y",
                                                  "camera_move", "fix_angle_x", "fix_angle_y", "lens_flare"};
    static constexpr std::string_view kLocked[] = {"name", "id", "model", "version", "format"};
    if (std::find(std::begin(kLocked), std::end(kLocked), field) != std::end(kLocked))
        return Result<void>::fail("\"" + std::string(field) + "\" is not a number of the record");
    return edit(key, "set", [field, value](Value& r, Kind) {
        const Value* was = r.find(field);
        if (was != nullptr && !was->is_number()) return Result<void>::fail("that key does not hold a number");
        const bool whole = std::find(std::begin(kWhole), std::end(kWhole), field) != std::end(kWhole) ||
                           (was != nullptr && was->is_integer() && value == std::floor(value));
        r.set(field, whole ? Value::from_integer(static_cast<std::int64_t>(std::llround(value))) : num(value));
        return Result<void>::ok();
    });
}

std::string Document::undo() {
    end_group();
    commit();
    if (at_ == 0) return {};
    const Step& step = steps_[--at_];
    for (std::size_t i = 0; i < kFiles; ++i)
        if (step.before[i]) {
            files_[i].root = step.before[i]->root;
            files_[i].dirty = true;
        }
    changed();
    return step.label;
}

std::string Document::redo() {
    end_group();
    commit();
    if (at_ >= steps_.size()) return {};
    const Step& step = steps_[at_++];
    for (std::size_t i = 0; i < kFiles; ++i)
        if (step.after[i]) {
            files_[i].root = step.after[i]->root;
            files_[i].dirty = true;
        }
    changed();
    return step.label;
}

bool Document::dirty() const {
    return std::any_of(files_.begin(), files_.end(), [](const File& f) { return f.dirty; });
}

Result<SaveReport> Document::save(int keep_backups) {
    commit();
    SaveReport report;
    std::vector<std::string> replaced;
    for (int i = 0; i < kFiles; ++i) {
        const File& f = files_[static_cast<std::size_t>(i)];
        std::error_code ec;
        if (f.dirty && f.root && fs::is_regular_file(root_ / relative(i), ec)) replaced.push_back(relative(i));
    }
    Result<std::string> kept = backup_files(root_, replaced, keep_backups);
    if (!kept) return Result<SaveReport>::fail(kept.error());
    report.backup = kept.value();
    for (int i = 0; i < kFiles; ++i) {
        File& f = files_[static_cast<std::size_t>(i)];
        if (!f.dirty || !f.root) continue;
        const Value* records = f.root->find(kLists[i]);
        // A file the mod never had and that got nothing is not made.
        if (!f.on_disk && (records == nullptr || records->array().empty())) {
            f.dirty = false;
            continue;
        }
        if (Result<void> written = write_text(root_ / relative(i), write_pretty(*f.root)); !written)
            return Result<SaveReport>::fail(written.error());
        f.dirty = false;
        f.on_disk = true;
        report.written.push_back(relative(i));
    }
    return Result<SaveReport>::ok(std::move(report));
}

// --- backups ---

std::vector<Backup> list_backups(const fs::path& mod_root) {
    std::vector<Backup> out;
    std::error_code ec;
    const fs::path dir = mod_root / kBackupFolder;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        Backup b;
        b.name = it->path().filename().generic_string();
        std::error_code walk;
        for (fs::recursive_directory_iterator f(it->path(), walk), last; !walk && f != last; f.increment(walk))
            if (f->is_regular_file(walk)) b.files.push_back(fs::relative(f->path(), it->path(), walk).generic_string());
        std::sort(b.files.begin(), b.files.end());
        out.push_back(std::move(b));
    }
    std::sort(out.begin(), out.end(), [](const Backup& a, const Backup& b) { return a.name > b.name; });
    return out;
}

namespace {
std::string fresh_backup_name(const fs::path& mod_root) {
    std::error_code ec;
    const std::time_t now = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&now));
    std::string name = stamp;
    for (int n = 2; fs::exists(mod_root / kBackupFolder / name, ec); ++n)
        name = std::string(stamp) + "_" + std::to_string(n);
    return name;
}

bool holds_retired(const Backup& b) {
    const std::string prefix = std::string(kRetiredFolder) + "/";
    return std::any_of(b.files.begin(), b.files.end(), [&](const std::string& f) { return f.starts_with(prefix); });
}

// The oldest saves' copies go; the files taken out of the mod as unused are the only copy there is and stay.
void prune_backups(const fs::path& mod_root, int keep) {
    std::error_code ec;
    std::size_t kept = 0;
    for (const Backup& b : list_backups(mod_root)) {
        if (holds_retired(b)) continue;
        if (++kept > static_cast<std::size_t>(std::max(keep, 1))) fs::remove_all(mod_root / kBackupFolder / b.name, ec);
    }
}
}  // namespace

Result<std::string> backup_files(const fs::path& mod_root, const std::vector<std::string>& relative, int keep) {
    std::vector<std::string> present;
    std::error_code ec;
    for (const std::string& r : relative)
        if (fs::is_regular_file(mod_root / r, ec)) present.push_back(r);
    if (present.empty()) return Result<std::string>::ok({});
    const std::string name = fresh_backup_name(mod_root);
    for (const std::string& r : present) {
        const fs::path to = mod_root / kBackupFolder / name / r;
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(mod_root / r, to, fs::copy_options::overwrite_existing, ec);
        if (ec) return Result<std::string>::fail("backup of " + r + " failed: " + ec.message());
    }
    prune_backups(mod_root, keep);
    return Result<std::string>::ok(std::move(name));
}

Result<std::string> retire_files(const fs::path& mod_root, const std::vector<std::string>& relative) {
    std::vector<std::string> present;
    std::error_code ec;
    for (const std::string& r : relative)
        if (fs::is_regular_file(mod_root / r, ec)) present.push_back(r);
    if (present.empty()) return Result<std::string>::ok({});
    const std::string name = fresh_backup_name(mod_root);
    for (const std::string& r : present) {
        const fs::path to = mod_root / kBackupFolder / name / kRetiredFolder / r;
        fs::create_directories(to.parent_path(), ec);
        fs::rename(mod_root / r, to, ec);
        if (ec) {
            // Another disk: copied, and removed only when the copy is whole.
            ec.clear();
            fs::copy_file(mod_root / r, to, fs::copy_options::overwrite_existing, ec);
            if (ec) return Result<std::string>::fail("moving " + r + " to the backups failed: " + ec.message());
            fs::remove(mod_root / r, ec);
        }
    }
    return Result<std::string>::ok(name);
}

Result<void> restore_backup(const fs::path& mod_root, std::string_view name, int keep) {
    if (!plain_name(name)) return Result<void>::fail("not a backup's name");
    std::vector<std::string> files;
    for (const Backup& b : list_backups(mod_root))
        if (b.name == name) files = b.files;
    if (files.empty()) return Result<void>::fail("no backup " + std::string(name));
    // A file taken out of the mod as unused goes back to where it was.
    const std::string retired = std::string(kRetiredFolder) + "/";
    const auto place = [&](const std::string& r) { return r.starts_with(retired) ? r.substr(retired.size()) : r; };
    std::vector<std::string> places;
    for (const std::string& r : files) places.push_back(place(r));
    // One more than asked for stays, so the backup being restored is not the one pruned.
    if (Result<std::string> kept = backup_files(mod_root, places, keep + 1); !kept)
        return Result<void>::fail(kept.error());
    std::error_code ec;
    for (const std::string& r : files) {
        fs::create_directories((mod_root / place(r)).parent_path(), ec);
        fs::copy_file(mod_root / kBackupFolder / name / r, mod_root / place(r), fs::copy_options::overwrite_existing,
                      ec);
        if (ec) return Result<void>::fail("restoring " + r + " failed: " + ec.message());
    }
    return Result<void>::ok();
}

}  // namespace sh::devtools::mapedit
