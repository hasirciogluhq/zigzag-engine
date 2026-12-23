#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/map/map_formats.hpp"

#include <atomic>
#include <format>

// map.dll: IMap. The document is map_document.cpp, the formats map_json.cpp and map_binary.cpp.
namespace zigzag {
namespace {

constexpr std::size_t kProblemsShown = 5;

std::string summary(const std::vector<MapProblem_t>& problems) {
    std::string text = std::format("{} problem(s)", problems.size());
    for (std::size_t i = 0; i < std::min(problems.size(), kProblemsShown); ++i) {
        text += (i == 0 ? ": " : "; ") + problems[i].text;
    }
    return problems.size() > kProblemsShown ? text + "; ..." : text;
}

class CMap final : public IMap {
public:
    void setCompression(ICompression* compression) override { m_compression.store(compression); }

    [[nodiscard]] MapPtr_t create() const override { return std::make_unique<CMapDocument>(); }

    [[nodiscard]] MapResult_t decode(std::span<const uint8_t> bytes, const MapLoadOptions_t& options) const override {
        if (bytes.size() > options.maxBytes) {
            return std::unexpected(std::format("{} bytes, more than the limit of {}", bytes.size(), options.maxBytes));
        }
        map_format::Document_t map = map_format::isBinary(bytes) ? map_format::readBinary(bytes, m_compression.load(), options.maxBytes)
                                                                 : map_format::readJson(bytes);
        if (!map) {
            return std::unexpected(std::move(map.error()));
        }
        if (!options.allowProblems) {
            if (const std::vector<MapProblem_t> problems = (*map)->validate(); !problems.empty()) {
                return std::unexpected(summary(problems));
            }
        }
        return MapPtr_t{std::move(*map)};
    }

    [[nodiscard]] std::expected<std::vector<uint8_t>, std::string> encode(const IMapDocument& map,
                                                                          const MapSaveOptions_t& options) const override {
        const auto& document = static_cast<const CMapDocument&>(map);  // create() and decode() are the only sources
        if (options.format == EMapFormat::kBinary) {
            return map_format::writeBinary(document, m_compression.load(), options);
        }
        if (options.codec) {
            return std::unexpected(std::string{"only the binary format is compressed"});
        }
        return map_format::writeJson(document);
    }

    [[nodiscard]] MapResult_t load(std::string_view path, const MapLoadOptions_t& options) const override {
        const ReadResult_t bytes = files::read(path);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        MapResult_t map = decode(*bytes, options);
        if (!map) {
            return std::unexpected(std::format("{}: {}", path, map.error()));
        }
        ZIGZAG_LOG_DEBUG("map", "loaded {} ({} entities, {} chunks)", path, (*map)->entities().size(), (*map)->chunks().size());
        return map;
    }

    void loadAsync(std::string_view path, const MapLoadOptions_t& options, MapLoadedFn done, void* user) const override {
        if (done == nullptr) {
            return;
        }
        auto result = std::make_shared<MapResult_t>();
        threading::runThen([this, path = std::string{path}, options, result] { *result = load(path, options); },
                           [done, user, result] { done(*result, user); });
    }

    std::expected<void, std::string> save(const IMapDocument& map, std::string_view path, const MapSaveOptions_t& options) const override {
        IFiles* fileSystem = files::get();
        if (fileSystem == nullptr) {
            return std::unexpected(std::string{"no files.dll to write with"});
        }
        const auto bytes = encode(map, options);
        if (!bytes) {
            return std::unexpected(std::format("{}: {}", path, bytes.error()));
        }
        return fileSystem->write(path, *bytes);
    }

private:
    std::atomic<ICompression*> m_compression{nullptr};
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CMap, IMap, kMapInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
