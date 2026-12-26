#pragma once

#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_shaders.hpp"

#include <array>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/vec4.hpp>
#include <nlohmann/json_fwd.hpp>

namespace zigzag {

// Interface: IMaterials (Materials001). material_system.cpp: lifecycle, templates, material files, instances.
// material_pipelines.cpp: shaders, the pipeline cache, prepare().
class CMaterialSystem final : public IMaterials {
public:
    bool initialize(const MaterialsDesc_t& desc) override;
    void shutdown() override;
    [[nodiscard]] const char* lastError() const override { return m_lastError.c_str(); }
    void pump() override;

    [[nodiscard]] MaterialTemplateId_t createTemplate(const MaterialTemplateDesc_t& desc) override;
    [[nodiscard]] MaterialTemplateId_t loadTemplate(std::string_view file) override;
    [[nodiscard]] MaterialTemplateId_t findTemplate(std::string_view name) const override;
    [[nodiscard]] MaterialTemplateInfo_t templateInfo(MaterialTemplateId_t id) const override;

    [[nodiscard]] MaterialPassId_t registerPass(const MaterialPassDesc_t& desc) override;

    [[nodiscard]] MaterialId_t create(MaterialTemplateId_t templateId) override;
    void destroy(MaterialId_t material) override;
    [[nodiscard]] bool alive(MaterialId_t material) const override { return findInstance(material) != nullptr; }
    [[nodiscard]] MaterialTemplateId_t templateOf(MaterialId_t material) const override;
    bool setFloat(MaterialId_t material, std::string_view name, float value) override;
    bool setVec(MaterialId_t material, std::string_view name, const glm::vec4& value) override;
    bool setColor(MaterialId_t material, std::string_view name, const glm::vec4& srgb) override;
    bool setInt(MaterialId_t material, std::string_view name, int32_t value) override;
    bool setBool(MaterialId_t material, std::string_view name, bool value) override;
    bool reset(MaterialId_t material, std::string_view name) override;
    bool setTexture(MaterialId_t material, std::string_view name, GpuTextureHandle_t texture, GpuSamplerHandle_t sampler) override;
    [[nodiscard]] std::string lastError(MaterialId_t material) const override;

    void prepare(std::span<const MaterialId_t> materials, MaterialPassId_t pass, EMaterialVariant variant,
                 std::span<PreparedMaterial_t> out) override;
    [[nodiscard]] GpuPipelineDesc_t describe(MaterialId_t material, MaterialPassId_t pass, EMaterialVariant variant) const override;
    [[nodiscard]] MaterialsStats_t stats() const override;

private:
    using ParsedFile = std::expected<nlohmann::json, std::string>;

    struct Template_t {
        uint32_t generation = 0;
        MaterialTemplateDesc_t desc;
        std::string file;
        EMaterialTemplateState state = EMaterialTemplateState::kReady;
        uint32_t revision = 0;
        std::string error;        // the material file's
        std::string shaderError;  // the last failed pipeline of this template
        WatchId_t watch = 0;
        uint32_t loadTicket = 0;  // the newest load; older results are dropped
        bool surfaceReported = false;  // that it has no surface shader is logged once
        bool motionReported = false;   // the same for its motion shader
    };

    struct Pass_t {
        uint32_t generation = 0;
        MaterialPassDesc_t desc;
    };

    struct UserTexture_t {
        GpuTextureHandle_t texture;
        GpuSamplerHandle_t sampler;
    };

    // One (template, pass, variant): its shaders, its pipeline and the layout of its parameter block.
    struct Entry_t {
        bool alive = true;
        uint32_t templateIndex = 0;
        uint32_t passIndex = 0;
        EMaterialVariant variant = EMaterialVariant::kNone;
        std::string name;
        ShaderId_t vertex = 0;
        ShaderId_t fragment = 0;
        uint32_t vertexVersion = 0;
        uint32_t fragmentVersion = 0;
        EMaterialStatus status = EMaterialStatus::kFallback;
        std::string error;
        bool dirty = true;  // look at the shaders again (set at creation and by IShaders::onChanged)
        GpuPipelineHandle_t pipeline;
        uint32_t revision = 0;  // changes whenever pipeline or layout change
        uint32_t blockSize = 0;
        std::vector<int32_t> offsets;  // per template parameter, -1: not in the block
        std::vector<uint32_t> sizes;
        uint32_t samplerCount = 0;  // fragment
    };

    // What prepare() hands out for one instance in one entry.
    struct Prepared_t {
        uint32_t entryRevision = 0;
        uint32_t instanceRevision = 0;
        std::vector<std::byte> block;
        std::vector<MaterialTextureBinding_t> bindings;
        uint32_t textureHash = 0;
    };

    struct Instance_t {
        uint32_t generation = 0;
        bool alive = false;
        uint32_t templateIndex = 0;
        std::vector<std::optional<glm::vec4>> values;  // per template parameter; empty: the default
        std::vector<UserTexture_t> textures;           // per template texture; invalid: the default
        uint32_t revision = 1;
        std::vector<std::pair<uint32_t, std::unique_ptr<Prepared_t>>> prepared;  // by entry index
    };

    struct GpuShader_t {
        uint32_t version = 0;
        GpuShaderHandle_t handle;
    };

    using AcceptsFn = bool (*)(EMaterialParamType type);

    // --- material_system.cpp
    bool fail(std::string message);
    [[nodiscard]] uint32_t nextGeneration() { return m_nextGeneration++; }
    void defineVars();
    [[nodiscard]] bool createDefaults();
    void createBuiltIns();
    void ensureFarDepth();
    [[nodiscard]] const Template_t* findTemplateSlot(MaterialTemplateId_t id) const;
    [[nodiscard]] const Pass_t* findPass(MaterialPassId_t id) const;
    [[nodiscard]] Instance_t* findInstance(MaterialId_t id);
    [[nodiscard]] const Instance_t* findInstance(MaterialId_t id) const { return const_cast<CMaterialSystem*>(this)->findInstance(id); }
    [[nodiscard]] uint32_t parameterIndex(uint32_t templateIndex, std::string_view name) const;
    bool setValue(MaterialId_t material, std::string_view name, const glm::vec4& value, AcceptsFn accepts);
    void setDesc(uint32_t index, const MaterialTemplateDesc_t& desc);
    static void remap(Instance_t& instance, const MaterialTemplateDesc_t& from, const MaterialTemplateDesc_t& to);
    void startLoad(uint32_t index);
    [[nodiscard]] std::expected<MaterialTemplateDesc_t, std::string> descFromFile(uint32_t index, const ParsedFile& parsed) const;
    void applyFile(uint32_t index, const ParsedFile& parsed);

    // --- material_pipelines.cpp
    void warmStandIns();
    ShaderId_t requestShader(uint32_t templateIndex, EMaterialPass pass, EMaterialVariant variant, bool vertex, bool noVertexInput);
    ShaderId_t loadShader(const std::string& file, const ShaderOptions_t& options);
    void requestSurfaceFallback(Entry_t& entry);
    void reportSurfaceFallback(uint32_t templateIndex);
    void requestMotion(Entry_t& entry);
    void reportMotionFallback(uint32_t templateIndex);
    [[nodiscard]] uint32_t entryFor(uint32_t templateIndex, uint32_t passIndex, EMaterialVariant variant);
    void destroyEntries(uint32_t templateIndex);
    static void onShaderChanged(ShaderId_t id, void* user);
    void markFailed(Entry_t& entry, std::string error);
    void resolve(Entry_t& entry);
    void build(Entry_t& entry, uint32_t vertexVersion, uint32_t fragmentVersion);
    void readLayout(Entry_t& entry);
    [[nodiscard]] GpuShaderHandle_t gpuShader(ShaderId_t id, uint32_t version, EShaderStage stage, std::string& error);
    [[nodiscard]] GpuShaderHandle_t gpuShaderHandle(ShaderId_t id) const;
    void prepareOne(MaterialId_t id, uint32_t passIndex, EMaterialVariant variant, PreparedMaterial_t& out);
    void fillOwn(Instance_t& instance, uint32_t instanceIndex, uint32_t entryIndex, PreparedMaterial_t& out);
    [[nodiscard]] static Prepared_t& preparedFor(Instance_t& instance, uint32_t entryIndex);
    void buildPrepared(const Instance_t& instance, const Entry_t& entry, Prepared_t& prepared) const;
    [[nodiscard]] MaterialTextureBinding_t binding(const Instance_t& instance, const MaterialTemplateDesc_t& desc, uint32_t slot) const;

    MaterialsDesc_t m_desc;
    IGraphics* m_graphics = nullptr;
    IShaders* m_shaders = nullptr;
    std::string m_lastError;
    uint32_t m_epoch = 1;
    uint32_t m_nextGeneration = 1;  // never reset: an id of an earlier initialize never resolves again
    uint32_t m_nextRevision = 1;
    uint64_t m_fileReloads = 0;

    std::vector<Template_t> m_templates;
    std::map<std::string, uint32_t, std::less<>> m_templateNames;
    std::map<std::string, uint32_t, std::less<>> m_files;
    std::vector<Pass_t> m_passes;
    std::vector<Instance_t> m_instances;
    std::vector<uint32_t> m_freeInstances;
    std::vector<Entry_t> m_entries;
    std::map<std::tuple<uint32_t, uint32_t, uint8_t>, uint32_t> m_entryIndex;
    std::unordered_map<ShaderId_t, GpuShader_t> m_gpuShaders;
    std::set<ShaderId_t> m_requested;

    std::array<GpuTextureHandle_t, 3> m_defaultTextures{};  // by EMaterialTextureDefault
    GpuSamplerHandle_t m_sampler;
    // "Very far" for templates with sceneDepth in a pass without it; made with the first such template.
    GpuTextureHandle_t m_farDepth;
    GpuSamplerHandle_t m_farDepthSampler;
};

}  // namespace zigzag
