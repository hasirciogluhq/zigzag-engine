#include "engine/assets/loader2d.hpp"

#include "engine/interface/i_files.hpp"

#include <nlohmann/json.hpp>
#include <stb_image.h>  // the implementation is compiled in skinned_loader.cpp

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace zigzag::loader2d {

namespace {

// ordered_json keeps the file's key order: Aseprite "hash" frames are indexed in that order by frameTags.
using Json = nlohmann::ordered_json;

// Parsing below throws (std::runtime_error, or nlohmann's exceptions for missing keys / wrong types); each loader
// catches once and turns it into an error string that names the file.
[[noreturn]] void fail(const std::string& message) {
    throw std::runtime_error(message);
}

Json parseJsonFile(const std::string& path) {
    const TextResult_t text = files::readText(path);
    if (!text) {
        fail(text.error());
    }
    Json json = Json::parse(*text, nullptr, false);
    if (json.is_discarded()) {
        fail("not valid JSON");
    }
    if (!json.is_object()) {
        fail("the top level is not a JSON object");
    }
    return json;
}

std::string resolveOrFail(const std::string& from, const std::string& relative) {
    auto resolved = resolvePath(from, relative);
    if (!resolved) {
        fail(resolved.error());
    }
    return *resolved;
}

std::shared_ptr<const Image_t> imageOrFail(const ImageLoadFn& image, const std::string& path) {
    ImageResult_t loaded = image(path);
    if (!loaded) {
        fail(loaded.error());
    }
    return *loaded;
}

PixelRect_t rectOf(const Json& j) {
    return {.x = j.at("x").get<int32_t>(), .y = j.at("y").get<int32_t>(), .width = j.at("w").get<int32_t>(), .height = j.at("h").get<int32_t>()};
}

// "#RRGGBB" or Tiled's "#AARRGGBB" -> RGBA 0..1.
glm::vec4 colorOf(const std::string& text) {
    const std::string_view hex = text.starts_with('#') ? std::string_view{text}.substr(1) : std::string_view{text};
    if (hex.size() != 6 && hex.size() != 8) {
        fail("bad colour: " + text);
    }
    const auto channel = [&](std::size_t at) {
        return static_cast<float>(std::stoul(std::string{hex.substr(at, 2)}, nullptr, 16)) / 255.0f;
    };
    if (hex.size() == 6) {
        return {channel(0), channel(2), channel(4), 1.0f};
    }
    return {channel(2), channel(4), channel(6), channel(0)};
}

// --- atlases ---

AtlasFrame_t readFrame(const std::string& name, const Json& j) {
    AtlasFrame_t frame;
    frame.name = name;
    const PixelRect_t sprite = rectOf(j.at("frame"));  // w and h of the sprite before any rotation
    frame.rotated = j.value("rotated", false);
    frame.rect = sprite;
    if (frame.rotated) {
        std::swap(frame.rect.width, frame.rect.height);
    }
    frame.sourceSize = {sprite.width, sprite.height};
    if (j.contains("sourceSize")) {
        frame.sourceSize = {j["sourceSize"].at("w").get<int32_t>(), j["sourceSize"].at("h").get<int32_t>()};
    }
    if (j.contains("spriteSourceSize")) {
        frame.offset = {j["spriteSourceSize"].at("x").get<int32_t>(), j["spriteSourceSize"].at("y").get<int32_t>()};
    }
    if (j.contains("pivot")) {
        frame.pivot = {j["pivot"].at("x").get<float>(), j["pivot"].at("y").get<float>()};
    }
    if (j.contains("duration")) {
        frame.duration = j["duration"].get<float>() / 1000.0f;
    }
    return frame;
}

anim::FrameClip_t readTag(const Json& tag, const std::vector<AtlasFrame_t>& frames) {
    anim::FrameClip_t clip;
    clip.name = tag.at("name").get<std::string>();
    const int from = tag.at("from").get<int>();
    const int to = tag.at("to").get<int>();
    if (from < 0 || to < from || to >= static_cast<int>(frames.size())) {
        fail("tag '" + clip.name + "' names frames outside the sheet");
    }
    for (int i = from; i <= to; ++i) {
        clip.frames.push_back({.image = i, .duration = frames[static_cast<std::size_t>(i)].duration, .event = {}});
    }
    const std::string direction = tag.value("direction", "forward");
    if (direction == "reverse" || direction == "pingpong_reverse") {
        std::ranges::reverse(clip.frames);
    } else if (direction != "forward" && direction != "pingpong") {
        fail("tag '" + clip.name + "': unknown direction '" + direction + "'");
    }
    clip.mode = direction.starts_with("pingpong") ? anim::EFrameLoop::kPingPong : anim::EFrameLoop::kLoop;
    // Aseprite writes "repeat" as a string count; 1 = play once.
    if (tag.contains("repeat")) {
        const Json& repeat = tag["repeat"];
        const int times = repeat.is_string() ? std::stoi(repeat.get<std::string>()) : repeat.get<int>();
        if (times == 1) {
            clip.mode = anim::EFrameLoop::kOnce;
        }
    }
    return clip;
}

AtlasSlice_t readSlice(const Json& j, std::size_t frameCount) {
    AtlasSlice_t slice;
    slice.name = j.at("name").get<std::string>();
    slice.data = j.value("data", "");
    for (const Json& k : j.at("keys")) {
        AtlasSliceKey_t key;
        key.frame = k.value("frame", 0);
        if (key.frame < 0 || static_cast<std::size_t>(key.frame) >= frameCount) {
            fail("slice '" + slice.name + "' names a frame outside the sheet");
        }
        key.bounds = rectOf(k.at("bounds"));
        if (k.contains("center")) {
            const PixelRect_t c = rectOf(k["center"]);
            key.hasNineSlice = true;
            key.nineSlice = {.left = c.x,
                             .top = c.y,
                             .right = key.bounds.width - c.x - c.width,
                             .bottom = key.bounds.height - c.y - c.height};
        }
        if (k.contains("pivot")) {
            key.hasPivot = true;
            key.pivot = {k["pivot"].at("x").get<int32_t>(), k["pivot"].at("y").get<int32_t>()};
        }
        slice.keys.push_back(key);
    }
    if (slice.keys.empty()) {
        fail("slice '" + slice.name + "' has no keys");
    }
    std::ranges::sort(slice.keys, {}, &AtlasSliceKey_t::frame);
    return slice;
}

Atlas_t readAtlas(const std::string& path, const Json& root, const ImageLoadFn& image) {
    if (root.contains("textures")) {
        fail("multi-texture atlases (\"textures\") are not supported: export one sheet per JSON");
    }
    if (!root.contains("frames")) {
        fail("not an atlas: no \"frames\"");
    }
    Atlas_t atlas;
    atlas.path = path;
    const Json& frames = root["frames"];
    if (frames.is_object()) {
        for (const auto& item : frames.items()) {
            atlas.frames.push_back(readFrame(item.key(), item.value()));
        }
    } else if (frames.is_array()) {
        for (const Json& value : frames) {
            atlas.frames.push_back(readFrame(value.value("filename", ""), value));
        }
    } else {
        fail("\"frames\" is neither an object nor an array");
    }
    if (atlas.frames.empty()) {
        fail("the atlas has no frames");
    }

    const Json& meta = root.at("meta");
    atlas.imagePath = resolveOrFail(path, meta.at("image").get<std::string>());
    atlas.image = imageOrFail(image, atlas.imagePath);
    for (const AtlasFrame_t& frame : atlas.frames) {
        const PixelRect_t& r = frame.rect;
        if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 || static_cast<uint32_t>(r.x + r.width) > atlas.image->width ||
            static_cast<uint32_t>(r.y + r.height) > atlas.image->height) {
            fail("frame '" + frame.name + "' lies outside the sheet image");
        }
    }
    for (const Json& tag : meta.value("frameTags", Json::array())) {
        atlas.clips.push_back(readTag(tag, atlas.frames));
    }
    for (const Json& slice : meta.value("slices", Json::array())) {
        atlas.slices.push_back(readSlice(slice, atlas.frames.size()));
    }
    return atlas;
}

// --- tilemaps ---

constexpr uint32_t kFlipX = 0x80000000u;
constexpr uint32_t kFlipY = 0x40000000u;
constexpr uint32_t kFlipDiagonal = 0x20000000u;
constexpr uint32_t kRotateHex120 = 0x10000000u;
constexpr uint32_t kGidMask = 0x0FFFFFFFu;

std::vector<Property_t> readProperties(const Json& owner, const std::string& from) {
    std::vector<Property_t> properties;
    for (const Json& j : owner.value("properties", Json::array())) {
        Property_t property;
        property.name = j.at("name").get<std::string>();
        const std::string type = j.value("type", "string");
        const Json& value = j.at("value");
        property.text = value.is_string() ? value.get<std::string>() : value.dump();
        property.number = value.is_number() ? value.get<double>() : (value.is_boolean() && value.get<bool>() ? 1.0 : 0.0);
        if (type == "int") {
            property.type = EPropertyType::kInt;
        } else if (type == "float") {
            property.type = EPropertyType::kFloat;
        } else if (type == "bool") {
            property.type = EPropertyType::kBool;
        } else if (type == "color") {
            property.type = EPropertyType::kColor;
        } else if (type == "file") {
            property.type = EPropertyType::kFile;
            if (auto resolved = resolvePath(from, property.text); resolved && !property.text.empty()) {
                property.text = *resolved;
            }
        } else if (type == "object") {
            property.type = EPropertyType::kObject;
        } else if (type == "class") {
            property.type = EPropertyType::kClass;
        }
        properties.push_back(std::move(property));
    }
    return properties;
}

bool boolProperty(const std::vector<Property_t>& properties, std::string_view name) {
    return std::ranges::any_of(properties, [&](const Property_t& p) { return p.name == name && p.type == EPropertyType::kBool && p.number != 0.0; });
}

// tilesets must be sorted by firstGid.
TileCell_t decodeCell(uint32_t raw, const std::vector<Tileset_t>& tilesets) {
    TileCell_t cell;
    cell.gid = raw & kGidMask;
    if (cell.gid == 0) {
        return cell;
    }
    cell.flipX = (raw & kFlipX) != 0;
    cell.flipY = (raw & kFlipY) != 0;
    cell.flipDiagonal = (raw & kFlipDiagonal) != 0;
    cell.rotateHex120 = (raw & kRotateHex120) != 0;
    for (std::size_t i = tilesets.size(); i-- > 0;) {
        if (tilesets[i].firstGid <= cell.gid) {
            cell.tileset = static_cast<int32_t>(i);
            cell.tile = static_cast<int32_t>(cell.gid - tilesets[i].firstGid);
            return cell;
        }
    }
    fail("tile gid " + std::to_string(cell.gid) + " belongs to no tileset");
}

std::vector<uint8_t> decodeBase64(std::string_view text) {
    std::vector<uint8_t> out;
    uint32_t bits = 0;
    int count = 0;
    for (const char c : text) {
        int value = -1;
        if (c >= 'A' && c <= 'Z') {
            value = c - 'A';
        } else if (c >= 'a' && c <= 'z') {
            value = c - 'a' + 26;
        } else if (c >= '0' && c <= '9') {
            value = c - '0' + 52;
        } else if (c == '+') {
            value = 62;
        } else if (c == '/') {
            value = 63;
        } else if (c == '=' || c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            continue;
        } else {
            fail("bad base64 tile data");
        }
        bits = (bits << 6) | static_cast<uint32_t>(value);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(static_cast<uint8_t>((bits >> count) & 0xFFu));
        }
    }
    return out;
}

std::vector<uint32_t> readTileData(const Json& layer, const std::string& name) {
    if (layer.contains("chunks")) {
        fail("layer '" + name + "': chunked data belongs to infinite maps, which are not supported");
    }
    const std::string compression = layer.value("compression", "");
    if (!compression.empty()) {
        fail("layer '" + name + "': compressed tile data (" + compression +
             ") is not supported; save the map with the CSV or uncompressed Base64 layer format");
    }
    const std::string encoding = layer.value("encoding", "csv");
    std::vector<uint32_t> raw;
    if (encoding == "csv") {
        for (const Json& gid : layer.at("data")) {
            raw.push_back(gid.get<uint32_t>());
        }
    } else if (encoding == "base64") {
        const std::vector<uint8_t> bytes = decodeBase64(layer.at("data").get<std::string>());
        if (bytes.size() % 4 != 0) {
            fail("layer '" + name + "': base64 data is not a whole number of tiles");
        }
        for (std::size_t i = 0; i < bytes.size(); i += 4) {  // little-endian
            raw.push_back(uint32_t{bytes[i]} | uint32_t{bytes[i + 1]} << 8 | uint32_t{bytes[i + 2]} << 16 | uint32_t{bytes[i + 3]} << 24);
        }
    } else {
        fail("layer '" + name + "': unknown encoding '" + encoding + "'");
    }
    return raw;
}

MapObject_t readObject(const Json& j, const std::vector<Tileset_t>& tilesets, const std::string& from) {
    if (j.contains("template")) {
        fail("object templates (.tj) are not supported: detach the object from its template in Tiled");
    }
    MapObject_t object;
    object.id = j.value("id", 0);
    object.name = j.value("name", "");
    object.type = j.value("type", j.value("class", ""));
    object.position = {j.value("x", 0.0f), j.value("y", 0.0f)};
    object.size = {j.value("width", 0.0f), j.value("height", 0.0f)};
    object.rotation = j.value("rotation", 0.0f);
    object.visible = j.value("visible", true);
    object.properties = readProperties(j, from);
    const auto points = [&](const Json& list) {
        for (const Json& p : list) {
            object.points.emplace_back(p.at("x").get<float>(), p.at("y").get<float>());
        }
    };
    if (j.value("point", false)) {
        object.shape = EObjectShape::kPoint;
    } else if (j.value("ellipse", false)) {
        object.shape = EObjectShape::kEllipse;
    } else if (j.contains("polygon")) {
        object.shape = EObjectShape::kPolygon;
        points(j["polygon"]);
    } else if (j.contains("polyline")) {
        object.shape = EObjectShape::kPolyline;
        points(j["polyline"]);
    } else if (j.contains("gid")) {
        object.shape = EObjectShape::kTile;
        object.tile = decodeCell(j["gid"].get<uint32_t>(), tilesets);
    } else if (j.contains("text")) {
        object.shape = EObjectShape::kText;
        object.text = j["text"].value("text", "");
    }
    return object;
}

Tileset_t readTileset(const Json& j, const std::string& from, const ImageLoadFn& image) {
    Tileset_t tileset;
    tileset.name = j.value("name", "");
    tileset.tileSize = {j.at("tilewidth").get<int32_t>(), j.at("tileheight").get<int32_t>()};
    tileset.tileCount = j.value("tilecount", 0);
    tileset.columns = j.value("columns", 0);
    tileset.margin = j.value("margin", 0);
    tileset.spacing = j.value("spacing", 0);
    if (j.contains("tileoffset")) {
        tileset.tileOffset = {j["tileoffset"].value("x", 0), j["tileoffset"].value("y", 0)};
    }
    if (j.contains("image")) {
        tileset.imagePath = resolveOrFail(from, j["image"].get<std::string>());
        tileset.image = imageOrFail(image, tileset.imagePath);
    }
    for (const Json& t : j.value("tiles", Json::array())) {
        TilesetTile_t tile;
        tile.id = t.at("id").get<int32_t>();
        tile.type = t.value("type", t.value("class", ""));
        tile.properties = readProperties(t, from);
        for (const Json& frame : t.value("animation", Json::array())) {
            tile.animation.push_back({.tile = frame.at("tileid").get<int32_t>(), .duration = frame.at("duration").get<float>() / 1000.0f});
        }
        if (t.contains("objectgroup")) {
            for (const Json& shape : t["objectgroup"].value("objects", Json::array())) {
                tile.collisionShapes.push_back(readObject(shape, {}, from));
            }
        }
        tile.collision = boolProperty(tile.properties, "collision") || !tile.collisionShapes.empty();
        if (t.contains("image")) {
            tile.imagePath = resolveOrFail(from, t["image"].get<std::string>());
            tile.image = imageOrFail(image, tile.imagePath);
        }
        tileset.tiles.push_back(std::move(tile));
    }
    std::ranges::sort(tileset.tiles, {}, &TilesetTile_t::id);
    return tileset;
}

// What a group passes down to its children.
struct Inherited_t {
    std::string group;
    bool visible = true;
    float opacity = 1.0f;
    glm::vec2 offset{0.0f};
    glm::vec2 parallax{1.0f};
    glm::vec4 tint{1.0f};
};

void readLayers(const Json& layers, const Inherited_t& parent, Tilemap_t& map) {
    for (const Json& j : layers) {
        MapLayer_t layer;
        layer.id = j.value("id", 0);
        layer.name = j.value("name", "");
        layer.group = parent.group;
        layer.visible = parent.visible && j.value("visible", true);
        layer.opacity = parent.opacity * j.value("opacity", 1.0f);
        layer.offset = parent.offset + glm::vec2{j.value("offsetx", 0.0f), j.value("offsety", 0.0f)};
        layer.parallax = parent.parallax * glm::vec2{j.value("parallaxx", 1.0f), j.value("parallaxy", 1.0f)};
        layer.tint = parent.tint * (j.contains("tintcolor") ? colorOf(j["tintcolor"].get<std::string>()) : glm::vec4{1.0f});
        layer.properties = readProperties(j, map.path);

        const std::string type = j.at("type").get<std::string>();
        if (type == "group") {
            const Inherited_t inner{.group = parent.group.empty() ? layer.name : parent.group + "/" + layer.name,
                                    .visible = layer.visible,
                                    .opacity = layer.opacity,
                                    .offset = layer.offset,
                                    .parallax = layer.parallax,
                                    .tint = layer.tint};
            readLayers(j.value("layers", Json::array()), inner, map);
            continue;
        }
        if (type == "tilelayer") {
            layer.type = ELayerType::kTiles;
            layer.size = {j.at("width").get<int32_t>(), j.at("height").get<int32_t>()};
            const std::vector<uint32_t> raw = readTileData(j, layer.name);
            if (raw.size() != static_cast<std::size_t>(layer.size.x) * static_cast<std::size_t>(layer.size.y)) {
                fail("layer '" + layer.name + "': " + std::to_string(raw.size()) + " tiles for a " + std::to_string(layer.size.x) + " x " +
                     std::to_string(layer.size.y) + " layer");
            }
            layer.cells.reserve(raw.size());
            for (const uint32_t gid : raw) {
                layer.cells.push_back(decodeCell(gid, map.tilesets));
            }
        } else if (type == "objectgroup") {
            layer.type = ELayerType::kObjects;
            for (const Json& object : j.value("objects", Json::array())) {
                layer.objects.push_back(readObject(object, map.tilesets, map.path));
            }
        } else if (type == "imagelayer") {
            layer.type = ELayerType::kImage;
            const std::string image = j.value("image", "");
            layer.imagePath = image.empty() ? "" : resolveOrFail(map.path, image);
        } else {
            fail("layer '" + layer.name + "': unknown type '" + type + "'");
        }
        map.layers.push_back(std::move(layer));
    }
}

math2d::Grid_t readGrid(const Json& root) {
    math2d::Grid_t grid;
    grid.tileSize = {root.at("tilewidth").get<float>(), root.at("tileheight").get<float>()};
    const std::string orientation = root.value("orientation", "orthogonal");
    const bool flat = root.value("staggeraxis", "y") == "x";
    grid.staggerOdd = root.value("staggerindex", "odd") == "odd";
    if (orientation == "orthogonal") {
        grid.type = math2d::EGrid::kOrthogonal;
    } else if (orientation == "isometric") {
        grid.type = math2d::EGrid::kIsometric;
    } else if (orientation == "staggered" || orientation == "hexagonal") {
        grid.type = flat ? math2d::EGrid::kHexFlat : math2d::EGrid::kHexPointy;
        grid.hexSide = orientation == "hexagonal" ? root.value("hexsidelength", 0.0f) : 0.0f;
    } else {
        fail("unknown orientation '" + orientation + "'");
    }
    return grid;
}

Tilemap_t readTilemap(const std::string& path, const Json& root, const ImageLoadFn& image) {
    if (root.value("type", "map") != "map") {
        fail("not a Tiled map (type is not \"map\")");
    }
    if (root.value("infinite", false)) {
        fail("infinite maps are not supported: turn \"Infinite\" off in the map properties");
    }
    Tilemap_t map;
    map.path = path;
    map.grid = readGrid(root);
    map.size = {root.at("width").get<int32_t>(), root.at("height").get<int32_t>()};
    if (root.contains("backgroundcolor")) {
        map.background = colorOf(root["backgroundcolor"].get<std::string>());
    }
    map.properties = readProperties(root, path);

    for (const Json& entry : root.value("tilesets", Json::array())) {
        Tileset_t tileset;
        const uint32_t firstGid = entry.at("firstgid").get<uint32_t>();
        if (entry.contains("source")) {
            const std::string source = resolveOrFail(path, entry["source"].get<std::string>());
            if (!source.ends_with(".tsj") && !source.ends_with(".json")) {
                fail("tileset '" + source + "': only JSON tilesets (.tsj) are supported, not XML (.tsx)");
            }
            try {
                tileset = readTileset(parseJsonFile(source), source, image);
            } catch (const std::exception& error) {
                fail("tileset " + source + ": " + error.what());
            }
            tileset.source = source;
        } else {
            tileset = readTileset(entry, path, image);
        }
        tileset.firstGid = firstGid;
        map.tilesets.push_back(std::move(tileset));
    }
    std::ranges::sort(map.tilesets, {}, &Tileset_t::firstGid);
    readLayers(root.at("layers"), {}, map);
    return map;
}

}  // namespace

std::expected<std::string, std::string> resolvePath(const std::string& from, const std::string& relative) {
    if (relative.empty() || relative.starts_with('/') || relative.find_first_of("\\:") != std::string::npos) {
        return std::unexpected("bad path '" + relative + "' in " + from);
    }
    std::vector<std::string> parts;
    const auto push = [&](std::string_view text) -> bool {
        std::size_t start = 0;
        while (start <= text.size()) {
            const std::size_t end = std::min(text.find('/', start), text.size());
            const std::string_view part = text.substr(start, end - start);
            if (part == "..") {
                if (parts.empty()) {
                    return false;
                }
                parts.pop_back();
            } else if (!part.empty() && part != ".") {
                parts.emplace_back(part);
            }
            start = end + 1;
        }
        return true;
    };
    const std::size_t slash = from.rfind('/');
    if (!push(slash == std::string::npos ? std::string_view{} : std::string_view{from}.substr(0, slash)) || !push(relative)) {
        return std::unexpected("path '" + relative + "' in " + from + " leaves the assets folder");
    }
    std::string out;
    for (const std::string& part : parts) {
        out += out.empty() ? part : "/" + part;
    }
    if (!files::isSafePath(out)) {
        return std::unexpected("bad path '" + relative + "' in " + from);
    }
    return out;
}

std::expected<Image_t, std::string> loadImage(const std::string& path) {
    const ReadResult_t bytes = files::read(path);
    if (!bytes) {
        return std::unexpected("image " + path + ": " + bytes.error());
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes->data(), static_cast<int>(bytes->size()), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        return std::unexpected("image " + path + ": cannot decode (" + std::string{stbi_failure_reason()} + ")");
    }
    Image_t image;
    image.path = path;
    image.width = static_cast<uint32_t>(width);
    image.height = static_cast<uint32_t>(height);
    image.pixels.assign(pixels, pixels + static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    stbi_image_free(pixels);
    return image;
}

std::expected<Atlas_t, std::string> loadAtlas(const std::string& path, const ImageLoadFn& image) {
    try {
        return readAtlas(path, parseJsonFile(path), image);
    } catch (const std::exception& error) {
        return std::unexpected("atlas " + path + ": " + error.what());
    }
}

std::expected<Tilemap_t, std::string> loadTilemap(const std::string& path, const ImageLoadFn& image) {
    try {
        return readTilemap(path, parseJsonFile(path), image);
    } catch (const std::exception& error) {
        return std::unexpected("tilemap " + path + ": " + error.what());
    }
}

}  // namespace zigzag::loader2d
