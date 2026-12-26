#include "engine/materials/files/material_file.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace zigzag::material_file {
namespace {

using json = nlohmann::json;

template <typename Enum>
struct Name_t {
    std::string_view name;
    Enum value;
};

constexpr std::array kParamTypes{
    Name_t<EMaterialParamType>{"float", EMaterialParamType::kFloat}, Name_t<EMaterialParamType>{"vec2", EMaterialParamType::kVec2},
    Name_t<EMaterialParamType>{"vec3", EMaterialParamType::kVec3},   Name_t<EMaterialParamType>{"vec4", EMaterialParamType::kVec4},
    Name_t<EMaterialParamType>{"color", EMaterialParamType::kColor}, Name_t<EMaterialParamType>{"int", EMaterialParamType::kInt},
    Name_t<EMaterialParamType>{"bool", EMaterialParamType::kBool},
};

constexpr std::array kTextureDefaults{
    Name_t<EMaterialTextureDefault>{"white", EMaterialTextureDefault::kWhite},
    Name_t<EMaterialTextureDefault>{"black", EMaterialTextureDefault::kBlack},
    Name_t<EMaterialTextureDefault>{"flat_normal", EMaterialTextureDefault::kFlatNormal},
};

constexpr std::array kBlends{
    Name_t<EGpuBlend>{"none", EGpuBlend::kNone},         Name_t<EGpuBlend>{"alpha", EGpuBlend::kAlpha},
    Name_t<EGpuBlend>{"premultiplied", EGpuBlend::kPremultiplied}, Name_t<EGpuBlend>{"additive", EGpuBlend::kAdditive},
    Name_t<EGpuBlend>{"multiply", EGpuBlend::kMultiply},
};

constexpr std::array kCompares{
    Name_t<EGpuCompare>{"never", EGpuCompare::kNever},       Name_t<EGpuCompare>{"less", EGpuCompare::kLess},
    Name_t<EGpuCompare>{"equal", EGpuCompare::kEqual},       Name_t<EGpuCompare>{"less_equal", EGpuCompare::kLessEqual},
    Name_t<EGpuCompare>{"greater", EGpuCompare::kGreater},   Name_t<EGpuCompare>{"not_equal", EGpuCompare::kNotEqual},
    Name_t<EGpuCompare>{"greater_equal", EGpuCompare::kGreaterEqual}, Name_t<EGpuCompare>{"always", EGpuCompare::kAlways},
};

constexpr std::array kCulls{
    Name_t<EGpuCullMode>{"none", EGpuCullMode::kNone},
    Name_t<EGpuCullMode>{"back", EGpuCullMode::kBack},
    Name_t<EGpuCullMode>{"front", EGpuCullMode::kFront},
};

constexpr std::array kQueues{
    Name_t<EMaterialQueue>{"background", EMaterialQueue::kBackground}, Name_t<EMaterialQueue>{"opaque", EMaterialQueue::kOpaque},
    Name_t<EMaterialQueue>{"alpha_test", EMaterialQueue::kAlphaTest},  Name_t<EMaterialQueue>{"transparent", EMaterialQueue::kTransparent},
    Name_t<EMaterialQueue>{"overlay", EMaterialQueue::kOverlay},
};

constexpr std::array<std::string_view, kMaterialPassCount> kPassNames{"color", "depth", "shadow"};

template <typename Enum, std::size_t N>
std::optional<Enum> lookup(const std::array<Name_t<Enum>, N>& table, const json& value) {
    if (!value.is_string()) {
        return std::nullopt;
    }
    const std::string& text = value.get_ref<const std::string&>();
    for (const Name_t<Enum>& entry : table) {
        if (entry.name == text) {
            return entry.value;
        }
    }
    return std::nullopt;
}

// A number, a bool or an array of up to four numbers -> vec4 (missing components 0).
std::optional<glm::vec4> toVec4(const json& value) {
    if (value.is_boolean()) {
        return glm::vec4{value.get<bool>() ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
    }
    if (value.is_number()) {
        return glm::vec4{value.get<float>(), 0.0f, 0.0f, 0.0f};
    }
    if (!value.is_array() || value.size() > 4) {
        return std::nullopt;
    }
    glm::vec4 result{0.0f};
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (!value[i].is_number()) {
            return std::nullopt;
        }
        result[static_cast<glm::length_t>(i)] = value[i].get<float>();
    }
    return result;
}

std::optional<std::string> readString(const json& object, const char* key, std::string fallback) {
    if (!object.contains(key)) {
        return fallback;
    }
    if (!object[key].is_string()) {
        return std::nullopt;
    }
    return object[key].get<std::string>();
}

std::expected<MaterialShaderDesc_t, std::string> readShader(const json& value) {
    if (!value.is_object()) {
        return std::unexpected("a pass must be an object or null");
    }
    MaterialShaderDesc_t shader;
    const std::optional<std::string> name = readString(value, "shader", "");
    const std::optional<std::string> vertex = readString(value, "vertex", shader.vertexEntry);
    const std::optional<std::string> fragment = readString(value, "fragment", shader.fragmentEntry);
    if (!name || name->empty() || !vertex || !fragment) {
        return std::unexpected("a pass needs \"shader\" and string \"vertex\" / \"fragment\"");
    }
    shader.shader = *name;
    shader.vertexEntry = *vertex;
    shader.fragmentEntry = *fragment;
    if (value.contains("defines")) {
        if (!value["defines"].is_object()) {
            return std::unexpected("\"defines\" must be an object of name: value");
        }
        for (const auto& [define, text] : value["defines"].items()) {
            if (!text.is_string()) {
                return std::unexpected("define " + define + " must be a string");
            }
            shader.defines.push_back({.name = define, .value = text.get<std::string>()});
        }
    }
    return shader;
}

// The surface or motion shader. A file with a colour shader of its own does not inherit the one of its base, which may place
// the vertices somewhere else: the engine's fallback takes its place.
std::optional<std::string> readExtraPass(const json& passes, const char* key, const MaterialShaderDesc_t& baseColor,
                                         const MaterialTemplateDesc_t& desc, MaterialShaderDesc_t& out) {
    if (passes.contains(key) && !passes[key].is_null()) {
        std::expected<MaterialShaderDesc_t, std::string> shader = readShader(passes[key]);
        if (!shader) {
            return std::string{key} + ": " + shader.error();
        }
        out = std::move(*shader);
        return std::nullopt;
    }
    const MaterialShaderDesc_t& color = desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)];
    if (passes.contains(key) || color.shader != baseColor.shader || color.vertexEntry != baseColor.vertexEntry) {
        out = {};
    }
    return std::nullopt;
}

std::optional<std::string> readPasses(const json& file, MaterialTemplateDesc_t& desc) {
    const MaterialShaderDesc_t base = desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)];
    if (!file.contains("passes")) {
        return std::nullopt;
    }
    if (!file["passes"].is_object()) {
        return "\"passes\" must be an object";
    }
    for (std::size_t pass = 0; pass < kMaterialPassCount; ++pass) {
        const std::string key{kPassNames[pass]};
        if (!file["passes"].contains(key)) {
            continue;
        }
        const json& value = file["passes"][key];
        if (value.is_null()) {
            desc.passes[pass] = {};
            continue;
        }
        std::expected<MaterialShaderDesc_t, std::string> shader = readShader(value);
        if (!shader) {
            return key + ": " + shader.error();
        }
        desc.passes[pass] = std::move(*shader);
    }
    if (std::optional<std::string> error = readExtraPass(file["passes"], "surface", base, desc, desc.surface)) {
        return error;
    }
    return readExtraPass(file["passes"], "motion", base, desc, desc.motion);
}

template <typename Item>
Item& upsert(std::vector<Item>& items, const std::string& name) {
    const auto found = std::ranges::find(items, name, &Item::name);
    if (found != items.end()) {
        return *found;
    }
    items.push_back({.name = name});
    return items.back();
}

std::optional<std::string> readParameters(const json& file, MaterialTemplateDesc_t& desc) {
    if (!file.contains("parameters")) {
        return std::nullopt;
    }
    if (!file["parameters"].is_array()) {
        return "\"parameters\" must be an array";
    }
    for (const json& entry : file["parameters"]) {
        if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) {
            return "a parameter needs a \"name\"";
        }
        const std::string name = entry["name"].get<std::string>();
        const std::optional<EMaterialParamType> type = lookup(kParamTypes, entry.contains("type") ? entry["type"] : json("float"));
        const std::optional<glm::vec4> value = toVec4(entry.contains("default") ? entry["default"] : json(0.0f));
        if (!type || !value) {
            return "parameter " + name + ": bad \"type\" or \"default\"";
        }
        MaterialParamDesc_t& param = upsert(desc.parameters, name);
        param.type = *type;
        param.defaultValue = *value;
    }
    return std::nullopt;
}

std::optional<std::string> readTextures(const json& file, MaterialTemplateDesc_t& desc) {
    if (!file.contains("textures")) {
        return std::nullopt;
    }
    if (!file["textures"].is_array()) {
        return "\"textures\" must be an array";
    }
    for (const json& entry : file["textures"]) {
        if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) {
            return "a texture needs a \"name\"";
        }
        const std::string name = entry["name"].get<std::string>();
        const std::optional<EMaterialTextureDefault> fallback = lookup(kTextureDefaults, entry.contains("default") ? entry["default"] : json("white"));
        if (!fallback) {
            return "texture " + name + ": \"default\" must be white, black or flat_normal";
        }
        upsert(desc.textures, name).defaultTexture = *fallback;
    }
    return std::nullopt;
}

std::optional<std::string> readDefaults(const json& file, MaterialTemplateDesc_t& desc) {
    if (!file.contains("defaults")) {
        return std::nullopt;
    }
    if (!file["defaults"].is_object()) {
        return "\"defaults\" must be an object of name: value";
    }
    for (const auto& [name, value] : file["defaults"].items()) {
        const auto found = std::ranges::find(desc.parameters, name, &MaterialParamDesc_t::name);
        const std::optional<glm::vec4> vector = toVec4(value);
        if (found == desc.parameters.end() || !vector) {
            return "default " + name + ": no such parameter or a bad value";
        }
        found->defaultValue = *vector;
    }
    return std::nullopt;
}

template <typename Enum, std::size_t N>
bool readEnum(const json& state, const char* key, const std::array<Name_t<Enum>, N>& table, Enum& out) {
    if (!state.contains(key)) {
        return true;
    }
    const std::optional<Enum> value = lookup(table, state[key]);
    if (value) {
        out = *value;
    }
    return value.has_value();
}

bool readBool(const json& state, const char* key, bool& out) {
    if (!state.contains(key)) {
        return true;
    }
    if (!state[key].is_boolean()) {
        return false;
    }
    out = state[key].get<bool>();
    return true;
}

std::optional<std::string> readState(const json& file, MaterialRenderState_t& state) {
    if (!file.contains("state")) {
        return std::nullopt;
    }
    const json& value = file["state"];
    if (!value.is_object()) {
        return "\"state\" must be an object";
    }
    const bool ok = readEnum(value, "blend", kBlends, state.blend) && readEnum(value, "depth_compare", kCompares, state.depthCompare) &&
                    readEnum(value, "cull", kCulls, state.cull) && readEnum(value, "queue", kQueues, state.queue) &&
                    readBool(value, "depth_test", state.depthTest) && readBool(value, "depth_write", state.depthWrite) &&
                    readBool(value, "cast_shadow", state.castShadow) && readBool(value, "scene_depth", state.sceneDepth);
    if (!ok) {
        return "\"state\": a bad value";
    }
    return std::nullopt;
}

}  // namespace

std::expected<json, std::string> parse(std::string_view text) {
    json file = json::parse(text, nullptr, false);
    if (file.is_discarded()) {
        return std::unexpected("not valid JSON");
    }
    if (!file.is_object()) {
        return std::unexpected("a material file must be a JSON object");
    }
    return file;
}

std::string baseName(const json& file) {
    if (file.contains("base") && file["base"].is_string()) {
        return file["base"].get<std::string>();
    }
    return {};
}

std::expected<MaterialTemplateDesc_t, std::string> toDesc(const json& file, std::string_view fileName, const MaterialTemplateDesc_t* base) {
    if (file.contains("base") && base == nullptr) {
        return std::unexpected("unknown \"base\" template: " + baseName(file));
    }
    MaterialTemplateDesc_t desc = base != nullptr ? *base : MaterialTemplateDesc_t{};
    const std::optional<std::string> name = readString(file, "name", std::string{fileName});
    if (!name || name->empty()) {
        return std::unexpected("\"name\" must be a non-empty string");
    }
    desc.name = *name;
    for (const auto read : {readPasses, readParameters, readTextures, readDefaults}) {
        if (std::optional<std::string> error = read(file, desc)) {
            return std::unexpected(std::move(*error));
        }
    }
    if (std::optional<std::string> error = readState(file, desc.state)) {
        return std::unexpected(std::move(*error));
    }
    if (desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)].shader.empty()) {
        return std::unexpected("no colour pass shader (\"passes\": {\"color\": {\"shader\": ...}} or a \"base\")");
    }
    return desc;
}

}  // namespace zigzag::material_file
