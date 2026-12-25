#pragma once

#include "engine/interface/i_materials.hpp"

#include <optional>
#include <string>
#include <vector>

// Template descriptions (docs/materials.md): the built-in ones and what a valid one is.
namespace zigzag::material_templates {

// The built-in templates start with the two stand-ins, so their template indices are fixed.
inline constexpr uint32_t kFallbackIndex = 0;  // flat grey: the material's shader is still compiling
inline constexpr uint32_t kErrorIndex = 1;     // magenta: it failed

[[nodiscard]] std::vector<MaterialTemplateDesc_t> builtIn();

// The reason a description cannot be used; nullopt: it is fine.
[[nodiscard]] std::optional<std::string> validate(const MaterialTemplateDesc_t& desc);

[[nodiscard]] const MaterialShaderDesc_t& shaderOf(const MaterialTemplateDesc_t& desc, EMaterialPass pass);

// The material does not draw in that pass.
[[nodiscard]] bool skippedIn(const MaterialTemplateDesc_t& desc, EMaterialPass pass);

// What the depth image holds: drawn in the surface pass, unless it is alpha tested and has no shader for it.
[[nodiscard]] bool hasSurface(const MaterialTemplateDesc_t& desc);

}  // namespace zigzag::material_templates
