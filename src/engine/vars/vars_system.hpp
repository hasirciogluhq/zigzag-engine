#pragma once

#include "engine/interface/i_vars.hpp"

#include <array>
#include <filesystem>
#include <map>
#include <memory>

namespace zigzag {

// Interface: IVars. One set of variables, commands and profiles.
class CVarSystem final : public IVars {
public:
    CVarSystem();

    bool define(const VarDesc_t& desc) override;
    [[nodiscard]] bool defined(std::string_view name) const override;
    std::expected<void, std::string> set(std::string_view name, const VarValue_t& value, EVarSource source) override;
    std::expected<void, std::string> setString(std::string_view name, std::string_view text, EVarSource source) override;
    void clear(std::string_view name, EVarSource source) override;
    void clearSource(EVarSource source) override;
    std::size_t commit() override;
    std::size_t commitLatched() override;

    [[nodiscard]] bool getBool(std::string_view name) const override;
    [[nodiscard]] int getInt(std::string_view name) const override;
    [[nodiscard]] float getFloat(std::string_view name) const override;
    [[nodiscard]] std::string getString(std::string_view name) const override;
    [[nodiscard]] std::optional<VarInfo_t> info(std::string_view name) const override;
    [[nodiscard]] std::vector<VarInfo_t> list(std::string_view prefix) const override;

    void onChange(std::string_view name, VarChangeFn callback, void* user) override;
    void removeOnChange(VarChangeFn callback, void* user) override;

    bool defineCommand(std::string_view name, std::string_view description, VarCommandFn command, void* user) override;
    std::string execute(std::string_view line, EVarSource source) override;
    [[nodiscard]] std::vector<std::string> complete(std::string_view prefix) const override;

    void defineProfile(std::string_view name, std::string_view description, const VarProfile_t& values) override;
    bool applyProfile(std::string_view name, EVarSource source) override;
    [[nodiscard]] std::vector<std::string> profiles() const override;

    bool loadFile(const std::string& path, EVarSource source) override;
    bool reloadChangedFiles() override;
    bool saveArchive(const std::string& path) const override;
    std::size_t applyLaunchArgs(std::span<const std::string> args) override;

    void setCheatsAllowed(bool allowed) override;
    [[nodiscard]] bool cheatsAllowed() const override { return m_cheats; }

    [[nodiscard]] std::vector<uint8_t> serializeReplicated(bool onlyChanged) override;
    bool applyReplicated(std::span<const uint8_t> bytes) override;

private:
    using Layers_t = std::array<std::optional<VarValue_t>, kVarSourceCount>;

    struct Var_t {
        VarDesc_t desc;
        Layers_t layers;                           // layers[kDefault] is always set
        VarValue_t value;                          // committed
        EVarSource source = EVarSource::kDefault;  // where `value` comes from
        bool latchedPending = false;
        bool replicationDirty = true;
    };
    struct Command_t {
        std::string description;
        VarCommandFn command = nullptr;
        void* user = nullptr;
    };
    struct Callback_t {
        std::string name;
        VarChangeFn callback = nullptr;
        void* user = nullptr;
    };
    struct Profile_t {
        std::string description;
        VarProfile_t values;
    };
    struct File_t {
        std::string path;
        EVarSource source = EVarSource::kConfig;
        std::filesystem::file_time_type modified;
    };

    [[nodiscard]] const Var_t* find(std::string_view name) const;
    std::expected<void, std::string> store(Var_t& var, VarValue_t value, EVarSource source);
    std::size_t apply(bool latched);
    bool readFile(const std::string& path, EVarSource source);
    std::string runStatement(std::span<const std::string> words, EVarSource source);
    [[nodiscard]] std::string describe(const Var_t& var) const;
    [[nodiscard]] std::string help(std::string_view prefix) const;

    std::map<std::string, Var_t, std::less<>> m_vars;
    // Values for names nobody has defined yet, kept as text until define().
    std::map<std::string, std::array<std::optional<std::string>, kVarSourceCount>, std::less<>> m_early;
    std::map<std::string, Command_t, std::less<>> m_commands;
    std::map<std::string, Profile_t, std::less<>> m_profiles;
    std::vector<Callback_t> m_callbacks;
    std::vector<File_t> m_files;
    bool m_cheats = false;
};

// Interface: IVarsFactory (VarsFactory001).
class CVarsFactory final : public IVarsFactory {
public:
    [[nodiscard]] IVars* createVars() override;

private:
    std::vector<std::unique_ptr<CVarSystem>> m_sets;
};

}  // namespace zigzag
