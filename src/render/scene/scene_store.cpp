// The scene's process-wide state: the frame the game is describing, the cells of the area files and the textures,
// and the C face of scene_c.h.

#include "render/scene/area_cells.h"
#include "render/scene/scene.h"
#include "render/scene/scene_c.h"

#include "formats/common/background_read.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <deque>
#include <map>
#include <set>
#include <thread>
#include <unordered_set>
#include <utility>

namespace sh::scene {
namespace {

// Maps whose files stay resident after they are left (begin_map): the one just left and the one before it, so a
// walk back through the door finds its cells, models and textures in memory.
constexpr std::uint32_t kMapsKept = 2;

// A loaded area file: its cells' stems and the map (Store::map) that last drew one of them.
struct AreaEntry {
    std::vector<std::string> stems;
    std::uint32_t used = 0;
};
struct TextureEntry {
    std::shared_ptr<const SceneTexture> texture;
    std::uint32_t used = 0;
};

// What a decoded texture holds in memory, its levels included; its GPU copy is about as big.
std::size_t memory_of(const TextureEntry& e) {
    if (!e.texture) return 0;
    std::size_t bytes = e.texture->rgba.size();
    for (const SceneTexture& level : e.texture->levels) bytes += level.rgba.size();
    return bytes;
}
struct ModelFile {
    std::map<std::string, std::shared_ptr<const LibraryModel>> models;  // by name
    std::uint32_t used = 0;
};

struct Store {
    Frame frame;
    FileReader reader;
    MipmapQuery mipmap_query;
    ModFileQuery mod_file_query;
    HiddenPieces hidden_source;
    std::set<std::string> hidden;  // what the resident cells and the early reads were read with
    LogFn log;
    std::map<std::string, std::shared_ptr<const CellMesh>> cells;   // by stem
    std::map<std::string, AreaEntry> areas;                         // read area files, by area
    std::set<std::string> areas_tried;
    std::set<std::string> missing_logged;
    std::map<std::pair<std::string, int>, TextureEntry> textures;
    std::map<std::uint64_t, std::shared_ptr<const SceneTexture>> prelit_textures;
    WaterSurface water;
    WaterPicture water_picture;
    // Library models by file, then by name (both "<ROOT>/<MODEL>" and "<ROOT>/#<index>"); a file read once.
    std::map<std::string, ModelFile, std::less<>> models;
    std::uint32_t generation = 0;
    std::uint32_t map = 0;       // counts begin_map(): the stamp of what the current map uses
    std::uint32_t released = 0;  // counts begin_map() calls that released files
    std::size_t cache_bytes = 0;     // set_texture_cache
    std::uint32_t cache_maps = 0;
    std::vector<CellRef> placed_cells;
    std::vector<ObjectRef> placed_objects;
    RefreshedTextures refreshed;
    // Area files read and parsed ahead of their first use (prefetch_area_files), by gamedata path.
    std::map<std::string, std::shared_ptr<BackgroundTask<Result<std::vector<CellMesh>>>>, std::less<>> early_cells;
    std::map<std::string, std::shared_ptr<BackgroundTask<Result<std::vector<LibraryModel>>>>, std::less<>> early_models;
    // Textures of the cells around the player decoded ahead of their first use (prefetch_cell_textures): the
    // decodes under way or done, the textures still to read, and the cells they were asked for.
    std::map<std::pair<std::string, int>, std::shared_ptr<BackgroundTask<Result<SceneTexture>>>> early_textures;
    std::deque<std::pair<std::string, int>> early_texture_queue;
    std::vector<std::string> early_texture_cells;
};

// The early read of `path` in `early`, taken out of it: true with the parse in `parsed` (left empty when the file
// could not be read), false when there is none.
template <typename Map, typename T>
bool take_early(Map& early, std::string_view path, std::optional<T>& parsed) {
    auto it = early.find(path);
    if (it == early.end()) return false;
    auto read = std::move(it->second);
    early.erase(it);
    parsed = read->take();
    return true;
}

void drop_early_textures(Store& s) {
    s.early_textures.clear();
    s.early_texture_queue.clear();
    s.early_texture_cells.clear();
}

Store& store() {
    static Store* s = new Store;  // never destroyed: renderers may outlive static destructors at exit
    return *s;
}

std::string upper(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

// "ER0402" -> "ER": the cell stem without its four grid digits.
std::string area_of(std::string_view stem) {
    return stem.size() > 4 ? std::string(stem.substr(0, stem.size() - 4)) : std::string(stem);
}

void load_area(const std::string& area) {
    Store& s = store();
    if (!s.areas_tried.insert(area).second) return;
    const std::string path = "maps/areas/" + area + ".glb";
    std::optional<Result<std::vector<CellMesh>>> parsed;
    if (!take_early(s.early_cells, path, parsed) && s.reader) {
        if (std::optional<std::vector<std::uint8_t>> bytes = s.reader(path))
            parsed = read_area_cells(*bytes, path, &s.hidden);
    }
    if (!parsed) {
        log(1, "[SCENE] " + path + ": not found; its cells stay undrawn");
        return;
    }
    Result<std::vector<CellMesh>>& cells = *parsed;
    if (!cells) {
        log(1, "[SCENE] " + cells.error());
        return;
    }
    std::size_t vertices = 0;
    AreaEntry& entry = s.areas[area];
    entry.used = s.map;
    const bool from_mod = s.mod_file_query && s.mod_file_query(path);
    for (CellMesh& c : cells.value()) {
        vertices += c.vertices.size();
        c.from_mod = from_mod;
        const std::string stem = c.stem;
        s.cells[stem] = std::make_shared<const CellMesh>(std::move(c));
        entry.stems.push_back(stem);
    }
    log(0, "[SCENE] " + path + ": " + std::to_string(cells.value().size()) + " cells, " + std::to_string(vertices) +
               " vertices");
}

}  // namespace

Frame& current_frame() { return store().frame; }

ViewerOverrides& viewer_overrides() {
    static ViewerOverrides overrides;
    return overrides;
}

const std::vector<CellRef>& placed_cells() { return store().placed_cells; }
const std::vector<ObjectRef>& placed_objects() { return store().placed_objects; }

void set_file_reader(FileReader reader) { store().reader = std::move(reader); }

void set_mipmap_query(MipmapQuery query) { store().mipmap_query = std::move(query); }

void set_mod_file_query(ModFileQuery query) { store().mod_file_query = std::move(query); }
void set_hidden_pieces(HiddenPieces source) { store().hidden_source = std::move(source); }

void set_log(LogFn log) { store().log = std::move(log); }

namespace {

// A texture's picture: a gamedata file, or "<glb>#<n>", a picture embedded in a mod's glb.
std::optional<std::vector<std::uint8_t>> texture_bytes(const std::string& path) {
    Store& s = store();
    if (!s.reader) return std::nullopt;
    const std::size_t hash = path.rfind(".glb#");
    if (hash == std::string::npos) return s.reader(path);
    const std::optional<std::vector<std::uint8_t>> glb = s.reader(std::string_view(path).substr(0, hash + 4));
    if (!glb) return std::nullopt;
    return glb_embedded_image(*glb, std::atoi(path.c_str() + hash + 5));
}

// A page of the disc is at most 256 texels a side: a larger picture is a mod's, and without mips it glitters far away.
bool hi_res(const SceneTexture& t) { return t.width > 256 || t.height > 256; }

bool embedded(const std::string& path) { return path.rfind(".glb#") != std::string::npos; }

}  // namespace

std::optional<std::vector<std::uint8_t>> read_scene_file(std::string_view relative) {
    Store& s = store();
    if (!s.reader) return std::nullopt;
    return s.reader(relative);
}

void log(int level, const std::string& message) {
    if (store().log) store().log(level, message);
}

std::shared_ptr<const CellMesh> find_cell(std::string_view stem) {
    Store& s = store();
    const std::string key = upper(stem);
    if (auto it = s.cells.find(key); it != s.cells.end()) return it->second;
    load_area(area_of(key));
    if (auto it = s.cells.find(key); it != s.cells.end()) return it->second;
    if (s.missing_logged.insert(key).second) log(1, "[SCENE] cell " + key + " is in no area file; it is not drawn");
    return nullptr;
}

std::shared_ptr<const LibraryModel> find_model(std::string_view file, std::string_view name, bool log_missing) {
    Store& s = store();
    auto fit = s.models.find(file);
    if (fit == s.models.end()) {
        fit = s.models.emplace(std::string(file), ModelFile{}).first;
        std::optional<Result<std::vector<LibraryModel>>> parsed;
        if (!take_early(s.early_models, file, parsed) && s.reader) {
            if (std::optional<std::vector<std::uint8_t>> bytes = s.reader(file)) parsed = read_glb_models(*bytes, file);
        }
        if (!parsed) {
            log(1, "[SCENE] " + std::string(file) + ": not found; its models stay undrawn");
        } else if (Result<std::vector<LibraryModel>>& models = *parsed; !models) {
            log(1, "[SCENE] " + models.error());
        } else {
            const bool from_mod = s.mod_file_query && s.mod_file_query(file);
            for (LibraryModel& m : models.value()) {
                m.mesh.from_mod = from_mod;
                auto shared = std::make_shared<const LibraryModel>(std::move(m));
                fit->second.models.emplace(shared->name, shared);
                if (!shared->index_name.empty()) fit->second.models.emplace(shared->index_name, shared);
            }
            log(0, "[SCENE] " + std::string(file) + ": " + std::to_string(models.value().size()) + " library models");
        }
    }
    fit->second.used = s.map;
    const std::string key = upper(name);
    if (auto it = fit->second.models.find(key); it != fit->second.models.end()) return it->second;
    if (log_missing && s.missing_logged.insert(std::string(file) + "#" + key).second)
        log(1, "[SCENE] model " + key + " is not in " + std::string(file) + "; it is not drawn");
    return nullptr;
}

std::string find_model_name(std::string_view file, std::string_view model) {
    find_model(file, model, false);  // reads the file on first use
    const std::string tail = "/" + upper(model);
    const ModelFile& models = store().models.find(file)->second;
    for (const auto& [name, entry] : models.models)
        if (name.size() > tail.size() && name.ends_with(tail)) return name;
    return {};
}

void prefetch_area_files(std::span<const AreaPrefetch> files) {
    Store& s = store();
    // An early read nothing took (the map before this one) goes: its parse would only hold memory.
    auto wanted = [&](const std::string& path, bool models) {
        return std::any_of(files.begin(), files.end(),
                           [&](const AreaPrefetch& f) { return f.path == path && f.models == models; });
    };
    std::erase_if(s.early_cells, [&](const auto& e) { return !wanted(e.first, false); });
    std::erase_if(s.early_models, [&](const auto& e) { return !wanted(e.first, true); });
    for (const AreaPrefetch& f : files) {
        if (f.models) {
            auto it = s.early_models.find(f.path);
            if (s.models.count(f.path) || (it != s.early_models.end() && it->second->key() == f.full_path)) continue;
            const std::string path = f.path;
            s.early_models[f.path] = BackgroundTask<Result<std::vector<LibraryModel>>>::read(
                f.full_path, [path](std::span<const std::uint8_t> bytes) { return read_glb_models(bytes, path); });
        } else {
            auto it = s.early_cells.find(f.path);
            if (s.areas_tried.count(f.area) || (it != s.early_cells.end() && it->second->key() == f.full_path))
                continue;
            const std::string path = f.path;
            s.early_cells[f.path] = BackgroundTask<Result<std::vector<CellMesh>>>::read(
                f.full_path, [path, hidden = s.hidden](std::span<const std::uint8_t> bytes) {
                    return read_area_cells(bytes, path, &hidden);
                });
        }
    }
}

void prefetch_model_files(std::span<const AreaPrefetch> files) {
    Store& s = store();
    for (const AreaPrefetch& f : files) {
        if (!f.models || s.models.count(f.path) || s.early_models.count(f.path)) continue;
        const std::string path = f.path;
        s.early_models[f.path] = BackgroundTask<Result<std::vector<LibraryModel>>>::read(
            f.full_path, [path](std::span<const std::uint8_t> bytes) { return read_glb_models(bytes, path); });
    }
}

namespace {

// The texture `key` decoded ahead (prefetch_cell_textures) enters the store as the decode of its first use would
// have; false when there is no early decode of it.
bool take_early_texture(Store& s, const std::pair<std::string, int>& key) {
    auto it = s.early_textures.find(key);
    if (it == s.early_textures.end()) return false;
    std::shared_ptr<BackgroundTask<Result<SceneTexture>>> task = std::move(it->second);
    s.early_textures.erase(it);
    std::optional<Result<SceneTexture>> decoded = task->take();
    std::shared_ptr<const SceneTexture> tex;
    if (decoded && *decoded)
        tex = std::make_shared<const SceneTexture>(std::move(decoded->value()));
    else
        log(1, "[SCENE] " + key.first + ": " + (decoded ? decoded->error() : std::string("not decoded")));
    s.textures.emplace(key, TextureEntry{tex, s.map});
    return true;
}

// Reading the pictures stays on the game's thread (the reader keeps state of its own): this much of a frame.
constexpr auto kEarlyReadBudget = std::chrono::microseconds(1000);

}  // namespace

void prefetch_cell_textures(std::span<const std::string> stems) {
    Store& s = store();
    if (!s.reader) return;
    if (!std::equal(stems.begin(), stems.end(), s.early_texture_cells.begin(), s.early_texture_cells.end())) {
        s.early_texture_cells.assign(stems.begin(), stems.end());
        std::vector<std::pair<std::string, int>> wanted;
        std::set<std::pair<std::string, int>> seen;
        for (const std::string& stem : stems) {
            // Only cells of an area already read: this never reads an area file itself.
            auto it = s.cells.find(upper(stem));
            if (it == s.cells.end() || !it->second) continue;
            for (const CellMaterial& m : it->second->materials) {
                const auto key = std::make_pair(m.texture, m.palette);
                if (!m.texture.empty() && !s.textures.count(key) && seen.insert(key).second) wanted.push_back(key);
            }
        }
        // Decodes for cells that went out of reach are dropped; their textures decode at their first use as before.
        std::erase_if(s.early_textures, [&](const auto& e) { return !seen.count(e.first); });
        s.early_texture_queue.assign(wanted.begin(), wanted.end());
    }
    const auto until = std::chrono::steady_clock::now() + kEarlyReadBudget;
    while (!s.early_texture_queue.empty() && std::chrono::steady_clock::now() < until) {
        const std::pair<std::string, int> key = std::move(s.early_texture_queue.front());
        s.early_texture_queue.pop_front();
        if (s.textures.count(key) || s.early_textures.count(key)) continue;
        // The same reads, in the same order, as prefetch_textures makes for the texture.
        std::optional<std::vector<std::uint8_t>> png = texture_bytes(key.first);
        if (!png) continue;
        const bool mipmapped = embedded(key.first) || (s.mipmap_query && s.mipmap_query(key.first));
        std::optional<std::vector<std::uint8_t>> tim;
        if (const std::string tim_path = tim_json_path(key.first); !tim_path.empty()) tim = s.reader(tim_path);
        const int palette = key.second;
        s.early_textures[key] = BackgroundTask<Result<SceneTexture>>::start(
            [png = std::move(*png), tim = std::move(tim), palette, mipmapped]() -> std::optional<Result<SceneTexture>> {
                Result<SceneTexture> decoded = decode_scene_texture(
                    png, tim ? std::span<const std::uint8_t>(*tim) : std::span<const std::uint8_t>(), palette);
                if (decoded) {
                    decoded.value().mipmapped = mipmapped || hi_res(decoded.value());
                    if (decoded.value().mipmapped) decoded.value().levels = mip_levels(decoded.value());
                }
                return decoded;
            });
    }
}

void prefetch_textures(std::span<const std::pair<std::string, int>> wanted) {
    Store& s = store();
    if (!s.reader) return;
    struct Job {
        std::pair<std::string, int> key;
        std::optional<std::vector<std::uint8_t>> png, tim;
        bool mipmapped = false;
        std::optional<SceneTexture> out;
        std::string error;
    };
    std::vector<Job> jobs;
    std::set<std::pair<std::string, int>> seen;
    for (const auto& key : wanted) {
        if (s.textures.count(key) || !seen.insert(key).second || take_early_texture(s, key)) continue;
        Job j;
        j.key = key;
        // The reader and the mipmap query keep state of their own: they run here, only the decoding is spread.
        j.png = texture_bytes(key.first);
        if (!j.png) continue;
        j.mipmapped = embedded(key.first) || (s.mipmap_query && s.mipmap_query(key.first));
        if (const std::string tim_path = tim_json_path(key.first); !tim_path.empty()) j.tim = s.reader(tim_path);
        jobs.push_back(std::move(j));
    }
    if (jobs.size() < 2) return;
    std::atomic<std::size_t> next{0};
    auto work = [&] {
        for (std::size_t i; (i = next.fetch_add(1)) < jobs.size();) {
            Job& j = jobs[i];
            auto decoded = decode_scene_texture(
                *j.png, j.tim ? std::span<const std::uint8_t>(*j.tim) : std::span<const std::uint8_t>(), j.key.second);
            if (!decoded) {
                j.error = decoded.error();
                continue;
            }
            j.out = std::move(decoded.value());
            j.out->mipmapped = j.mipmapped || hi_res(*j.out);
            if (j.out->mipmapped) j.out->levels = mip_levels(*j.out);
        }
    };
    const std::size_t threads =
        std::min<std::size_t>({jobs.size(), std::max(1u, std::thread::hardware_concurrency()), std::size_t{16}});
    std::vector<std::thread> pool;
    for (std::size_t t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (std::thread& t : pool) t.join();
    for (Job& j : jobs) {
        std::shared_ptr<const SceneTexture> tex;
        if (j.out)
            tex = std::make_shared<const SceneTexture>(std::move(*j.out));
        else
            log(1, "[SCENE] " + j.key.first + ": " + j.error);
        s.textures.emplace(j.key, TextureEntry{tex, s.map});
    }
}

std::shared_ptr<const SceneTexture> find_texture(const std::string& path, int palette) {
    Store& s = store();
    const auto key = std::make_pair(path, palette);
    if (auto it = s.textures.find(key); it != s.textures.end()) {
        it->second.used = s.map;
        return it->second.texture;
    }
    if (take_early_texture(s, key)) return s.textures.find(key)->second.texture;
    std::shared_ptr<const SceneTexture> tex;
    std::optional<std::vector<std::uint8_t>> png;
    png = texture_bytes(path);
    if (png) {
        std::optional<std::vector<std::uint8_t>> tim;
        const std::string tim_path = tim_json_path(path);
        if (!tim_path.empty() && s.reader) tim = s.reader(tim_path);
        auto decoded = decode_scene_texture(*png, tim ? std::span<const std::uint8_t>(*tim) : std::span<const std::uint8_t>(),
                                            palette);
        if (decoded) {
            decoded.value().mipmapped =
                embedded(path) || hi_res(decoded.value()) || (s.mipmap_query && s.mipmap_query(path));
            tex = std::make_shared<const SceneTexture>(std::move(decoded.value()));
        } else {
            log(1, "[SCENE] " + path + ": " + decoded.error());
        }
    } else {
        log(1, "[SCENE] " + path + ": not found; drawn white");
    }
    s.textures.emplace(key, TextureEntry{tex, s.map});
    return tex;
}

void add_prelit_texture(std::uint64_t key, int width, int height, const std::uint8_t* rgba) {
    Store& s = store();
    if (key == 0 || rgba == nullptr || width <= 0 || height <= 0 || s.prelit_textures.count(key)) return;
    SceneTexture t;
    t.width = width;
    t.height = height;
    t.rgba.assign(rgba, rgba + static_cast<std::size_t>(width) * height * 4);
    t.mipmapped = hi_res(t);
    s.prelit_textures.emplace(key, std::make_shared<const SceneTexture>(std::move(t)));
}

std::shared_ptr<const SceneTexture> prelit_texture(std::uint64_t key) {
    Store& s = store();
    auto it = s.prelit_textures.find(key);
    return it == s.prelit_textures.end() ? nullptr : it->second;
}

void refresh_textures(const std::function<bool(const std::string& path)>& match) {
    Store& s = store();
    for (auto it = s.textures.begin(); it != s.textures.end();) {
        if (!match(it->first.first)) {
            ++it;
            continue;
        }
        s.refreshed.textures.push_back(it->first);
        it = s.textures.erase(it);
    }
    // A decode ahead of a picture that changed is of the old picture.
    std::erase_if(s.early_textures, [&](const auto& e) { return match(e.first.first); });
}

void refresh_prelit_texture(std::uint64_t key) {
    Store& s = store();
    if (s.prelit_textures.erase(key) > 0) s.refreshed.prelit.push_back(key);
}

RefreshedTextures take_refreshed_textures() { return std::exchange(store().refreshed, {}); }

void set_water_surface(WaterSurface surface) { store().water = std::move(surface); }
const WaterSurface& water_surface() { return store().water; }
void set_water_picture(const WaterPicture& picture) { store().water_picture = picture; }
const WaterPicture& water_picture() { return store().water_picture; }

bool water_surface_placed() {
    Store& s = store();
    if (s.water.material.empty()) return false;
    for (const CellRef& ref : s.placed_cells) {
        auto it = s.cells.find(ref.stem);
        if (it == s.cells.end() || !it->second) continue;
        for (const CellMaterial& m : it->second->materials)
            if (m.unpictured == s.water.material) return true;
    }
    return false;
}

void forget_assets() {
    Store& s = store();
    s.cells.clear();
    s.areas_tried.clear();
    s.missing_logged.clear();
    s.textures.clear();
    s.prelit_textures.clear();
    s.models.clear();
    s.areas.clear();
    s.placed_cells.clear();
    s.placed_objects.clear();
    s.refreshed = {};
    s.early_cells.clear();
    s.early_models.clear();
    drop_early_textures(s);
    ++s.generation;
}

std::uint32_t asset_generation() { return store().generation; }

std::vector<LoadedTexture> loaded_textures() {
    std::vector<LoadedTexture> out;
    for (const auto& [key, entry] : store().textures) out.push_back({key.first, key.second, entry.texture});
    return out;
}

std::vector<LoadedModel> loaded_models() {
    std::vector<LoadedModel> out;
    for (const auto& [file, entry] : store().models)
        for (const auto& [name, model] : entry.models)
            if (model && name == model->name) out.push_back({file, model});
    return out;
}

std::vector<std::shared_ptr<const CellMesh>> loaded_cells() {
    std::vector<std::shared_ptr<const CellMesh>> out;
    for (const auto& [stem, cell] : store().cells)
        if (cell) out.push_back(cell);
    return out;
}

void begin_map() {
    Store& s = store();
    drop_early_textures(s);
    ++s.map;
    if (s.map <= kMapsKept) return;
    const std::uint32_t oldest_kept = s.map - kMapsKept;

    std::set<std::string> dropped_stems;
    std::set<std::string> kept_stems;
    for (auto it = s.areas.begin(); it != s.areas.end();) {
        if (it->second.used >= oldest_kept) {
            kept_stems.insert(it->second.stems.begin(), it->second.stems.end());
            ++it;
            continue;
        }
        dropped_stems.insert(it->second.stems.begin(), it->second.stems.end());
        s.areas_tried.erase(it->first);
        it = s.areas.erase(it);
    }
    std::size_t cells = 0;
    for (const std::string& stem : dropped_stems)
        if (!kept_stems.count(stem)) cells += s.cells.erase(stem);

    std::size_t files = 0;
    for (auto it = s.models.begin(); it != s.models.end();) {
        if (it->second.used >= oldest_kept) {
            ++it;
        } else {
            it = s.models.erase(it);
            ++files;
        }
    }

    // A texture stays while a resident cell or model draws with it: the renderers keep their GPU copy for as long
    // as the mesh, and the surface queries read its texels.
    std::set<std::pair<std::string, int>> drawn;
    auto note = [&drawn](const CellMesh& mesh) {
        for (const CellMaterial& m : mesh.materials)
            if (!m.texture.empty()) drawn.emplace(m.texture, m.palette);
    };
    for (const auto& [stem, mesh] : s.cells)
        if (mesh) note(*mesh);
    for (const auto& [file, entry] : s.models)
        for (const auto& [name, model] : entry.models)
            if (model) note(model->mesh);
    // Past those, the cache keeps the most recently drawn ones that were drawn recently enough and fit its size.
    std::vector<std::pair<std::uint32_t, decltype(s.textures)::iterator>> spare;
    std::size_t kept_bytes = 0;
    for (auto it = s.textures.begin(); it != s.textures.end(); ++it) {
        if (it->second.used >= oldest_kept || drawn.count(it->first)) {
            kept_bytes += memory_of(it->second);
        } else {
            spare.emplace_back(it->second.used, it);
        }
    }
    std::stable_sort(spare.begin(), spare.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    const std::uint32_t cache_maps = std::max(s.cache_maps, kMapsKept);
    const std::uint32_t oldest_cached = s.map > cache_maps ? s.map - cache_maps : 0;
    std::size_t textures = 0, cached = 0;
    for (const auto& [used, it] : spare) {
        const std::size_t bytes = memory_of(it->second);
        if (s.cache_bytes > 0 && used >= oldest_cached && kept_bytes + bytes <= s.cache_bytes) {
            kept_bytes += bytes;
            ++cached;
            continue;
        }
        s.textures.erase(it);
        ++textures;
    }
    if (s.cache_bytes > 0)
        log(0, "[SCENE] texture cache: " + std::to_string(s.textures.size()) + " textures, " +
                   std::to_string(kept_bytes >> 20) + " MB (" + std::to_string(cached) + " of maps left " +
                   std::to_string(kMapsKept) + "+ maps ago), " + std::to_string(textures) + " released");

    if (cells + files + textures == 0) return;
    ++s.released;
    log(0, "[SCENE] released " + std::to_string(cells) + " cells, " + std::to_string(files) + " model files and " +
               std::to_string(textures) + " textures of maps left " + std::to_string(kMapsKept) + "+ maps ago");
}

std::uint32_t release_generation() { return store().released; }

void set_texture_cache(std::size_t bytes, std::uint32_t maps) {
    store().cache_bytes = bytes;
    store().cache_maps = maps;
}

bool texture_resident(const std::string& path, int palette) {
    return store().textures.count(std::make_pair(path, palette)) != 0;
}

std::unordered_set<const CellMesh*> resident_meshes() {
    Store& s = store();
    std::unordered_set<const CellMesh*> out;
    for (const auto& [stem, mesh] : s.cells)
        if (mesh) out.insert(mesh.get());
    for (const auto& [file, entry] : s.models)
        for (const auto& [name, model] : entry.models)
            if (model) out.insert(&model->mesh);
    return out;
}

}  // namespace sh::scene

using namespace sh::scene;

extern "C" void ShScene_SetCamera(const double rot[9], const double trans[3], float h, float ofsX, float ofsY) {
    Frame& f = current_frame();
    f.world = true;
    std::copy(rot, rot + 9, f.camera.rot.begin());
    std::copy(trans, trans + 3, f.camera.trans.begin());
    f.h = h;
    f.geom_ofs_x = ofsX;
    f.geom_ofs_y = ofsY;
}

extern "C" void ShScene_SetLighting(const ShSceneLighting* light) {
    if (light == nullptr) return;
    Lighting& l = current_frame().light;
    l.mode = light->mode;
    std::copy(light->tint, light->tint + 3, l.tint.begin());
    std::copy(light->farColor, light->farColor + 3, l.far_color.begin());
    l.ambient = light->ambient;
    l.max_intensity = light->maxIntensity;
    l.depth_cue = light->depthCue;
    l.fog = light->fog != 0;
    std::copy(light->lightVec, light->lightVec + 3, l.light_vec.begin());
    std::copy(light->lightPos, light->lightPos + 3, l.light_pos.begin());
}

extern "C" void ShScene_AddCell(const char* stem, int cellX, int cellZ) {
    if (stem == nullptr || *stem == '\0') return;
    current_frame().cells.push_back({upper(stem), cellX, cellZ});
}

extern "C" int ShScene_AddPrelit(const ShScenePrelit* mesh) {
    if (mesh == nullptr || mesh->vertexCount <= 0 || mesh->indexCount < 3) return -1;
    if (mesh->textureKey != 0) add_prelit_texture(mesh->textureKey, mesh->textureWidth, mesh->textureHeight, mesh->rgba);
    PrelitMesh m;
    m.texture_key = mesh->textureKey;
    m.blend = mesh->blend == 1 ? Blend::Additive : (mesh->blend == 2 ? Blend::Average : Blend::Opaque);
    m.fade = mesh->fade;
    m.casts_shadow = mesh->noShadow == 0;
    m.vertices.resize(static_cast<std::size_t>(mesh->vertexCount));
    for (int i = 0; i < mesh->vertexCount; ++i) {
        const ShScenePrelitVertex& s = mesh->vertices[i];
        m.vertices[static_cast<std::size_t>(i)] = {s.x, s.y, s.z, s.u, s.v, s.r, s.g, s.b, s.a};
    }
    m.indices.assign(mesh->indices, mesh->indices + mesh->indexCount);
    current_frame().prelit.push_back(std::move(m));
    return static_cast<int>(current_frame().prelit.size()) - 1;
}

extern "C" unsigned ShScene_AddObject(const char* file, const char* name, const double rot[9], const double trans[3],
                                      int* otGroup) {
    if (file == nullptr || name == nullptr || rot == nullptr || trans == nullptr) return 0;
    const std::shared_ptr<const LibraryModel> model = find_model(file, name);
    if (!model || model->mesh.indices.empty()) return 0;
    if (otGroup != nullptr) *otGroup = model->ot_group;
    Frame& f = current_frame();
    ObjectRef o;
    o.mesh = std::shared_ptr<const CellMesh>(model, &model->mesh);
    std::copy(rot, rot + 9, o.rot.begin());
    std::copy(trans, trans + 3, o.trans.begin());
    f.objects.push_back(std::move(o));
    return static_cast<unsigned>(kObjectItem) + static_cast<unsigned>(f.objects.size());
}

extern "C" void ShScene_FrameEnd(void) {
    Frame& f = current_frame();
    ++f.serial;
    if (Store& s = store(); s.hidden_source) {
        const std::vector<std::string> now = s.hidden_source();
        if (now.size() != s.hidden.size() || !std::all_of(now.begin(), now.end(), [&s](const std::string& piece) {
                return s.hidden.count(piece) != 0;
            })) {
            // The cells were baked with the other list: every area is read again at its next use.
            s.hidden = std::set<std::string>(now.begin(), now.end());
            s.cells.clear();
            s.areas.clear();
            s.areas_tried.clear();
            s.early_cells.clear();
            s.placed_cells.clear();
            ++s.released;
            log(0, "[SCENE] " + std::to_string(now.size()) + " hidden pieces of the map: the cells are read again");
        }
    }
    if (!f.cells.empty()) {
        Store& s = store();
        s.placed_cells.swap(f.cells);
        s.placed_objects.swap(f.objects);
        // The areas this map draws stay resident through the next begin_map() calls (kMapsKept).
        for (const CellRef& ref : s.placed_cells)
            if (auto it = s.areas.find(area_of(ref.stem)); it != s.areas.end()) it->second.used = s.map;
    }
    f.world = false;
    f.water_depth = 0;
    f.flakes.clear();
    f.cells.clear();
    f.prelit.clear();
    f.objects.clear();
}
