#pragma once

#include "engine/map/map_document.hpp"

// The two file formats of a map document (docs/map.md). Readers check everything about the file itself; what
// IMapDocument::validate() covers is checked by the caller.
namespace zigzag::map_format {

using Document_t = std::expected<std::unique_ptr<CMapDocument>, std::string>;
using Bytes_t = std::expected<std::vector<uint8_t>, std::string>;

[[nodiscard]] Bytes_t writeJson(const CMapDocument& map);
[[nodiscard]] Document_t readJson(std::span<const uint8_t> bytes);

[[nodiscard]] bool isBinary(std::span<const uint8_t> bytes);
[[nodiscard]] Bytes_t writeBinary(const CMapDocument& map, const ICompression* compression, const MapSaveOptions_t& options);
[[nodiscard]] Document_t readBinary(std::span<const uint8_t> bytes, const ICompression* compression, uint64_t maxBytes);

}  // namespace zigzag::map_format
