#pragma once

#include "engine/interface/i_materials.hpp"

#include <expected>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

// Material files (docs/materials.md): a small JSON file that makes a template, usually by changing a built-in one.
namespace zigzag::material_file {

// Text -> JSON object. Pure; runs in the load job.
[[nodiscard]] std::expected<nlohmann::json, std::string> parse(std::string_view text);

// The "base" template the file starts from ("" = none).
[[nodiscard]] std::string baseName(const nlohmann::json& file);

// The template description the file names. base: the description of baseName(file), nullptr when there is none.
// fileName is the name when the file has no "name".
[[nodiscard]] std::expected<MaterialTemplateDesc_t, std::string> toDesc(const nlohmann::json& file, std::string_view fileName,
                                                                        const MaterialTemplateDesc_t* base);

}  // namespace zigzag::material_file
