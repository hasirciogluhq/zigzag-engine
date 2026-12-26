#include "engine/materials/templates/templates.hpp"

#include <set>
#include <utility>

namespace zigzag::material_templates {
namespace {

constexpr float kDefaultRoughness = 0.4472136f;  // 1 / sqrt(5): specular power 48, today's default

std::array<MaterialShaderDesc_t, kMaterialPassCount> meshPasses(const std::string& shader, const std::string& colorFragment) {
    return {MaterialShaderDesc_t{.shader = shader, .fragmentEntry = colorFragment},
            MaterialShaderDesc_t{.shader = shader, .fragmentEntry = "fragment_depth"},
            MaterialShaderDesc_t{.shader = shader, .fragmentEntry = "fragment_depth"}};
}

MaterialParamDesc_t param(std::string name, EMaterialParamType type, glm::vec4 value) {
    return {.name = std::move(name), .type = type, .defaultValue = value};
}

MaterialParamDesc_t scalar(std::string name, float value) {
    return param(std::move(name), EMaterialParamType::kFloat, glm::vec4{value, 0.0f, 0.0f, 0.0f});
}

MaterialTemplateDesc_t standInDesc(const char* name, const char* fragment) {
    MaterialTemplateDesc_t desc{.name = name, .passes = meshPasses("material_fallback", fragment)};
    desc.state.cull = EGpuCullMode::kNone;
    return desc;
}

MaterialTemplateDesc_t litDesc() {
    MaterialTemplateDesc_t desc{.name = "lit", .passes = meshPasses("material_lit", "fragment_main")};
    desc.parameters = {param("base_color", EMaterialParamType::kColor, glm::vec4{1.0f}),
                       param("emissive", EMaterialParamType::kVec3, glm::vec4{0.0f}),
                       scalar("grid_strength", 0.0f),
                       scalar("metallic", 0.0f),
                       scalar("roughness", kDefaultRoughness),
                       scalar("specular", 0.18f),
                       scalar("occlusion_strength", 1.0f),
                       scalar("normal_scale", 1.0f),
                       scalar("alpha_cutoff", 0.5f)};
    desc.textures = {{.name = "base_color_map", .defaultTexture = EMaterialTextureDefault::kWhite},
                     {.name = "normal_map", .defaultTexture = EMaterialTextureDefault::kFlatNormal},
                     {.name = "metallic_roughness_map", .defaultTexture = EMaterialTextureDefault::kWhite},
                     {.name = "occlusion_map", .defaultTexture = EMaterialTextureDefault::kWhite}};
    desc.surface = {.shader = "material_lit", .fragmentEntry = "fragment_surface"};
    desc.state.cull = EGpuCullMode::kNone;  // today's materials are double sided by default
    return desc;
}

MaterialTemplateDesc_t rimDesc() {
    MaterialTemplateDesc_t desc = litDesc();
    desc.name = "rim";
    desc.passes = meshPasses("material_lit", "fragment_rim");
    desc.parameters.push_back(scalar("rim_amount", 0.8f));
    return desc;
}

MaterialTemplateDesc_t unlitDesc() {
    MaterialTemplateDesc_t desc{.name = "unlit", .passes = meshPasses("material_unlit", "fragment_main")};
    desc.parameters = {param("base_color", EMaterialParamType::kColor, glm::vec4{1.0f}),
                       param("emissive", EMaterialParamType::kVec3, glm::vec4{0.0f}), scalar("alpha_cutoff", 0.5f)};
    desc.textures = {{.name = "base_color_map", .defaultTexture = EMaterialTextureDefault::kWhite}};
    desc.surface = {.shader = "material_unlit", .fragmentEntry = "fragment_surface"};
    desc.state.cull = EGpuCullMode::kNone;
    return desc;
}

MaterialTemplateDesc_t spriteDesc() {
    MaterialTemplateDesc_t desc{.name = "sprite"};
    desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)] = {.shader = "material_sprite"};
    desc.parameters = {param("color", EMaterialParamType::kColor, glm::vec4{1.0f}), scalar("alpha_cutoff", 0.5f)};
    desc.textures = {{.name = "sprite_map", .defaultTexture = EMaterialTextureDefault::kWhite}};
    desc.state = {.blend = EGpuBlend::kAlpha,
                  .depthTest = false,
                  .depthWrite = false,
                  .cull = EGpuCullMode::kNone,
                  .queue = EMaterialQueue::kTransparent,
                  .castShadow = false};
    return desc;
}

MaterialTemplateDesc_t spriteLitDesc() {
    MaterialTemplateDesc_t desc = spriteDesc();
    desc.name = "sprite_lit";
    desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)] = {
        .shader = "material_sprite", .fragmentEntry = "fragment_lit", .defines = {{.name = "ZIGZAG_SPRITE_LIT"}}};
    desc.textures.push_back({.name = "normal_map", .defaultTexture = EMaterialTextureDefault::kFlatNormal});
    return desc;
}

MaterialTemplateDesc_t skyDesc() {
    MaterialTemplateDesc_t desc{.name = "sky"};
    desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)] = {.shader = "material_sky"};
    desc.parameters = {param("tint", EMaterialParamType::kColor, glm::vec4{1.0f})};
    desc.state = {.depthTest = false,
                  .depthWrite = false,
                  .cull = EGpuCullMode::kNone,
                  .queue = EMaterialQueue::kBackground,
                  .castShadow = false};
    return desc;
}

}  // namespace

std::vector<MaterialTemplateDesc_t> builtIn() {
    return {standInDesc("zigzag_fallback", "fragment_fallback"), standInDesc("zigzag_error", "fragment_error"),
            litDesc(), rimDesc(), unlitDesc(), spriteDesc(), spriteLitDesc(), skyDesc()};
}

std::optional<std::string> validate(const MaterialTemplateDesc_t& desc) {
    if (desc.name.empty()) {
        return "a template needs a name";
    }
    if (desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)].shader.empty()) {
        return desc.name + ": no colour pass shader";
    }
    if (desc.parameters.size() > kMaterialMaxParameters || desc.textures.size() > kMaterialMaxTextures) {
        return desc.name + ": too many parameters or textures";
    }
    if (desc.state.sceneDepth && desc.state.queue != EMaterialQueue::kTransparent && desc.state.queue != EMaterialQueue::kOverlay) {
        return desc.name + ": scene depth needs the transparent or overlay queue";
    }
    if (desc.state.sceneDepth && desc.textures.size() > kMaterialSceneDepthSlot) {
        return desc.name + ": scene depth takes the last texture slot, at most 7 textures are left";
    }
    std::set<std::string> names;
    for (const MaterialParamDesc_t& p : desc.parameters) {
        if (p.name.empty() || !names.insert(p.name).second) {
            return desc.name + ": empty or repeated parameter name " + p.name;
        }
    }
    for (const MaterialTextureDesc_t& t : desc.textures) {
        if (t.name.empty() || !names.insert(t.name).second) {
            return desc.name + ": empty or repeated texture name " + t.name;
        }
    }
    return std::nullopt;
}

const MaterialShaderDesc_t& shaderOf(const MaterialTemplateDesc_t& desc, EMaterialPass pass) {
    if (pass == EMaterialPass::kMotion) {
        return desc.motion;
    }
    return pass == EMaterialPass::kSurface ? desc.surface : desc.passes[static_cast<std::size_t>(pass)];
}

bool hasSurface(const MaterialTemplateDesc_t& desc) {
    const MaterialRenderState_t& state = desc.state;
    return (state.queue == EMaterialQueue::kOpaque || state.queue == EMaterialQueue::kAlphaTest) && state.depthWrite &&
           state.blend == EGpuBlend::kNone;
}

bool skippedIn(const MaterialTemplateDesc_t& desc, EMaterialPass pass) {
    if (pass == EMaterialPass::kSurface) {
        return !hasSurface(desc) || (desc.surface.shader.empty() && desc.state.queue == EMaterialQueue::kAlphaTest);
    }
    if (pass == EMaterialPass::kMotion) {
        return !hasSurface(desc);
    }
    if (shaderOf(desc, pass).shader.empty()) {
        return true;
    }
    if (pass == EMaterialPass::kColor) {
        return false;
    }
    const EMaterialQueue queue = desc.state.queue;
    const bool solid = queue == EMaterialQueue::kOpaque || queue == EMaterialQueue::kAlphaTest;
    return !solid || (pass == EMaterialPass::kShadow && !desc.state.castShadow);
}

}  // namespace zigzag::material_templates
