#include "engine/vars/vars_system.hpp"

#include "engine/interface/i_log.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <set>

namespace zigzag {
namespace {

constexpr std::array<std::string_view, 4> kTypeNames{"bool", "int", "float", "string"};
constexpr std::array<std::string_view, kVarSourceCount> kSourceNames{"default", "config", "launch", "user", "server"};

EVarType typeOf(const VarValue_t& value) {
    return static_cast<EVarType>(value.index());
}

std::string toText(const VarValue_t& value) {
    switch (typeOf(value)) {
        case EVarType::kBool: return std::get<bool>(value) ? "1" : "0";
        case EVarType::kInt: return std::format("{}", std::get<int>(value));
        case EVarType::kFloat: return std::format("{}", std::get<float>(value));
        case EVarType::kString: return std::get<std::string>(value);
    }
    return {};
}

std::optional<VarValue_t> parse(std::string_view text, EVarType type) {
    switch (type) {
        case EVarType::kBool:
            if (text == "1" || text == "true" || text == "on" || text == "yes") return true;
            if (text == "0" || text == "false" || text == "off" || text == "no") return false;
            return std::nullopt;
        case EVarType::kInt: {
            int number = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
            if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
            return number;
        }
        case EVarType::kFloat: {
            const std::string copy{text};
            char* end = nullptr;
            const float number = std::strtof(copy.c_str(), &end);
            if (copy.empty() || end != copy.c_str() + copy.size()) return std::nullopt;
            return number;
        }
        case EVarType::kString: return std::string{text};
    }
    return std::nullopt;
}

// The value as the variable's type, if it can be that without losing anything ("3" -> 3, 3 -> 3.0, but not 1.5 -> int).
std::optional<VarValue_t> convert(const VarValue_t& value, EVarType type) {
    return typeOf(value) == type ? value : parse(toText(value), type);
}

float asNumber(const VarValue_t& value) {
    return typeOf(value) == EVarType::kInt ? static_cast<float>(std::get<int>(value)) : std::get<float>(value);
}

std::expected<void, std::string> validate(const VarDesc_t& desc, const VarValue_t& value) {
    const EVarType type = typeOf(value);
    if (type == EVarType::kInt || type == EVarType::kFloat) {
        if (desc.minimum && asNumber(value) < *desc.minimum) return std::unexpected(std::format("minimum is {}", *desc.minimum));
        if (desc.maximum && asNumber(value) > *desc.maximum) return std::unexpected(std::format("maximum is {}", *desc.maximum));
    }
    if (type == EVarType::kString && !desc.choices.empty() && !std::ranges::contains(desc.choices, std::get<std::string>(value))) {
        std::string allowed;
        for (const std::string& choice : desc.choices) {
            allowed += (allowed.empty() ? "" : ", ") + choice;
        }
        return std::unexpected("allowed values: " + allowed);
    }
    return {};
}

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

// Splits a console line into statements (';') of words (spaces); "double quotes" keep both inside a word.
std::vector<std::vector<std::string>> tokenize(std::string_view line) {
    std::vector<std::vector<std::string>> statements(1);
    std::string word;
    bool quoted = false;
    bool hasWord = false;
    const auto endWord = [&] {
        if (hasWord) statements.back().push_back(std::move(word));
        word.clear();
        hasWord = false;
    };
    for (const char c : line) {
        if (c == '"') {
            quoted = !quoted;
            hasWord = true;
        } else if (!quoted && (c == ' ' || c == '\t')) {
            endWord();
        } else if (!quoted && c == ';') {
            endWord();
            statements.emplace_back();
        } else {
            word += c;
            hasWord = true;
        }
    }
    endWord();
    std::erase_if(statements, [](const auto& words) { return words.empty(); });
    return statements;
}

void putU16(std::vector<uint8_t>& out, std::size_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void putText(std::vector<uint8_t>& out, std::string_view text) {
    putU16(out, text.size());
    out.insert(out.end(), text.begin(), text.end());
}

std::optional<uint16_t> takeU16(std::span<const uint8_t>& bytes) {
    if (bytes.size() < 2) return std::nullopt;
    const uint16_t value = static_cast<uint16_t>(bytes[0] | (bytes[1] << 8));
    bytes = bytes.subspan(2);
    return value;
}

std::optional<std::string> takeText(std::span<const uint8_t>& bytes) {
    const std::optional<uint16_t> size = takeU16(bytes);
    if (!size || bytes.size() < *size) return std::nullopt;
    std::string text(reinterpret_cast<const char*>(bytes.data()), *size);
    bytes = bytes.subspan(*size);
    return text;
}

std::filesystem::file_time_type modifiedTime(const std::string& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type{} : time;
}

}  // namespace

CVarSystem::CVarSystem() {
    defineCommand("help", "help [prefix]: lists variables and commands", [](std::span<const std::string> args, void* user) {
        return static_cast<CVarSystem*>(user)->help(args.empty() ? std::string_view{} : args[0]);
    }, this);
    defineCommand("reset", "reset <name>: drops the user value of a variable", [](std::span<const std::string> args, void* user) {
        if (args.empty()) return std::string{"usage: reset <name>"};
        static_cast<CVarSystem*>(user)->clear(args[0], EVarSource::kUser);
        return std::string{};
    }, this);
    defineCommand("profile", "profile [name]: lists profiles or applies one", [](std::span<const std::string> args, void* user) {
        auto* self = static_cast<CVarSystem*>(user);
        if (!args.empty()) {
            return self->applyProfile(args[0], EVarSource::kUser) ? std::format("profile {} applied", args[0])
                                                                  : std::format("unknown profile: {}", args[0]);
        }
        std::string text;
        for (const auto& [name, profile] : self->m_profiles) {
            text += std::format("{}{} - {}", text.empty() ? "" : "\n", name, profile.description);
        }
        return text;
    }, this);
}

// --- variables ---

const CVarSystem::Var_t* CVarSystem::find(std::string_view name) const {
    const auto found = m_vars.find(name);
    return found != m_vars.end() ? &found->second : nullptr;
}

bool CVarSystem::define(const VarDesc_t& desc) {
    const EVarType type = typeOf(desc.defaultValue);
    if (const Var_t* existing = find(desc.name)) {
        return typeOf(existing->desc.defaultValue) == type;
    }
    const bool number = type == EVarType::kInt || type == EVarType::kFloat;
    if (desc.name.empty() || desc.name.find_first_of(" \t;\"") != std::string::npos || m_commands.contains(desc.name) ||
        ((desc.minimum || desc.maximum) && !number) || !validate(desc, desc.defaultValue)) {
        ZIGZAG_LOG_ERROR("vars", "bad variable definition: '{}'", desc.name);
        return false;
    }

    Var_t& var = m_vars[desc.name];
    var.desc = desc;
    var.layers[0] = desc.defaultValue;
    var.value = desc.defaultValue;

    // Values that arrived before the definition (a config file read early, a profile, the server).
    if (const auto early = m_early.find(desc.name); early != m_early.end()) {
        for (std::size_t source = 1; source < kVarSourceCount; ++source) {
            if (const auto& text = early->second[source]) {
                if (const auto result = setString(desc.name, *text, static_cast<EVarSource>(source)); !result) {
                    ZIGZAG_LOG_WARN("vars", "{} = '{}' ({}) refused: {}", desc.name, *text, kSourceNames[source], result.error());
                }
            }
        }
        m_early.erase(early);
    }
    // A new variable starts with its real value: there is no "old value" anyone has seen.
    for (std::size_t source = kVarSourceCount; source-- > 0;) {
        if (var.layers[source]) {
            var.value = *var.layers[source];
            var.source = static_cast<EVarSource>(source);
            break;
        }
    }
    return true;
}

bool CVarSystem::defined(std::string_view name) const {
    return find(name) != nullptr;
}

std::expected<void, std::string> CVarSystem::store(Var_t& var, VarValue_t value, EVarSource source) {
    const EVarType type = typeOf(var.desc.defaultValue);
    std::optional<VarValue_t> typed = convert(value, type);
    if (!typed) {
        return std::unexpected(std::format("expects a {}", kTypeNames[static_cast<std::size_t>(type)]));
    }
    if (auto valid = validate(var.desc, *typed); !valid) {
        return valid;
    }
    if (hasFlag(var.desc.flags, EVarFlags::kReadOnly) && source != EVarSource::kDefault) {
        return std::unexpected("read-only");
    }
    const bool fromOutside = source == EVarSource::kConfig || source == EVarSource::kLaunch || source == EVarSource::kUser;
    if (hasFlag(var.desc.flags, EVarFlags::kCheat) && fromOutside && !m_cheats) {
        return std::unexpected("cheats are not allowed");
    }
    if (source == EVarSource::kDefault) {
        var.desc.defaultValue = *typed;
    }
    var.layers[static_cast<std::size_t>(source)] = std::move(*typed);
    return {};
}

std::expected<void, std::string> CVarSystem::set(std::string_view name, const VarValue_t& value, EVarSource source) {
    if (const auto found = m_vars.find(name); found != m_vars.end()) {
        return store(found->second, value, source);
    }
    if (source == EVarSource::kUser || source == EVarSource::kDefault) {
        return std::unexpected("unknown variable");
    }
    m_early[std::string{name}][static_cast<std::size_t>(source)] = toText(value);
    return {};
}

std::expected<void, std::string> CVarSystem::setString(std::string_view name, std::string_view text, EVarSource source) {
    return set(name, VarValue_t{std::string{text}}, source);
}

void CVarSystem::clear(std::string_view name, EVarSource source) {
    if (source == EVarSource::kDefault) {
        return;
    }
    if (const auto found = m_vars.find(name); found != m_vars.end()) {
        found->second.layers[static_cast<std::size_t>(source)].reset();
    }
    if (const auto early = m_early.find(name); early != m_early.end()) {
        early->second[static_cast<std::size_t>(source)].reset();
    }
}

void CVarSystem::clearSource(EVarSource source) {
    if (source == EVarSource::kDefault) {
        return;
    }
    for (auto& [name, var] : m_vars) {
        var.layers[static_cast<std::size_t>(source)].reset();
    }
    for (auto& [name, layers] : m_early) {
        layers[static_cast<std::size_t>(source)].reset();
    }
}

std::size_t CVarSystem::apply(bool latched) {
    std::size_t changed = 0;
    for (auto& [name, var] : m_vars) {
        std::size_t top = kVarSourceCount - 1;
        while (!var.layers[top]) {
            --top;  // layers[0] is always set
        }
        const VarValue_t& wanted = *var.layers[top];
        if (wanted == var.value) {
            var.source = static_cast<EVarSource>(top);
            var.latchedPending = false;
            continue;
        }
        if (hasFlag(var.desc.flags, EVarFlags::kLatched) && !latched) {
            var.latchedPending = true;
            continue;
        }
        const VarValue_t old = std::exchange(var.value, wanted);
        var.source = static_cast<EVarSource>(top);
        var.latchedPending = false;
        var.replicationDirty = true;
        ++changed;
        const VarChange_t change{.name = name, .oldValue = &old, .value = &var.value, .source = var.source};
        for (std::size_t i = 0; i < m_callbacks.size(); ++i) {  // by index: a callback may add callbacks
            if (m_callbacks[i].name.empty() || m_callbacks[i].name == name) {
                m_callbacks[i].callback(change, m_callbacks[i].user);
            }
        }
    }
    return changed;
}

std::size_t CVarSystem::commit() {
    return apply(false);
}

std::size_t CVarSystem::commitLatched() {
    return apply(true);
}

bool CVarSystem::getBool(std::string_view name) const {
    const Var_t* var = find(name);
    if (var == nullptr) return false;
    switch (typeOf(var->value)) {
        case EVarType::kBool: return std::get<bool>(var->value);
        case EVarType::kInt: return std::get<int>(var->value) != 0;
        case EVarType::kFloat: return std::get<float>(var->value) != 0.0f;
        case EVarType::kString: return parse(std::get<std::string>(var->value), EVarType::kBool).value_or(false) == VarValue_t{true};
    }
    return false;
}

int CVarSystem::getInt(std::string_view name) const {
    const Var_t* var = find(name);
    if (var == nullptr) return 0;
    switch (typeOf(var->value)) {
        case EVarType::kBool: return std::get<bool>(var->value) ? 1 : 0;
        case EVarType::kInt: return std::get<int>(var->value);
        case EVarType::kFloat: return static_cast<int>(std::get<float>(var->value));
        case EVarType::kString: return std::get<int>(parse(std::get<std::string>(var->value), EVarType::kInt).value_or(0));
    }
    return 0;
}

float CVarSystem::getFloat(std::string_view name) const {
    const Var_t* var = find(name);
    if (var == nullptr) return 0.0f;
    switch (typeOf(var->value)) {
        case EVarType::kBool: return std::get<bool>(var->value) ? 1.0f : 0.0f;
        case EVarType::kInt: return static_cast<float>(std::get<int>(var->value));
        case EVarType::kFloat: return std::get<float>(var->value);
        case EVarType::kString: return std::get<float>(parse(std::get<std::string>(var->value), EVarType::kFloat).value_or(0.0f));
    }
    return 0.0f;
}

std::string CVarSystem::getString(std::string_view name) const {
    const Var_t* var = find(name);
    return var != nullptr ? toText(var->value) : std::string{};
}

std::optional<VarInfo_t> CVarSystem::info(std::string_view name) const {
    const Var_t* var = find(name);
    if (var == nullptr) return std::nullopt;
    return VarInfo_t{.desc = var->desc, .value = var->value, .source = var->source, .latchedPending = var->latchedPending};
}

std::vector<VarInfo_t> CVarSystem::list(std::string_view prefix) const {
    std::vector<VarInfo_t> result;
    for (const auto& [name, var] : m_vars) {
        if (name.starts_with(prefix)) {
            result.push_back({.desc = var.desc, .value = var.value, .source = var.source, .latchedPending = var.latchedPending});
        }
    }
    return result;
}

void CVarSystem::onChange(std::string_view name, VarChangeFn callback, void* user) {
    if (callback != nullptr) {
        m_callbacks.push_back({.name = std::string{name}, .callback = callback, .user = user});
    }
}

void CVarSystem::removeOnChange(VarChangeFn callback, void* user) {
    std::erase_if(m_callbacks, [&](const Callback_t& item) { return item.callback == callback && item.user == user; });
}

// --- console ---

bool CVarSystem::defineCommand(std::string_view name, std::string_view description, VarCommandFn command, void* user) {
    if (name.empty() || command == nullptr || defined(name) || m_commands.contains(name)) {
        return false;
    }
    m_commands[std::string{name}] = {.description = std::string{description}, .command = command, .user = user};
    return true;
}

std::string CVarSystem::describe(const Var_t& var) const {
    std::string text = std::format("{} = \"{}\" (default \"{}\", from {})", var.desc.name, toText(var.value), toText(var.desc.defaultValue),
                                   kSourceNames[static_cast<std::size_t>(var.source)]);
    if (var.latchedPending) text += " [new value waiting]";
    if (!var.desc.description.empty()) text += " - " + var.desc.description;
    return text;
}

std::string CVarSystem::help(std::string_view prefix) const {
    std::string text;
    for (const auto& [name, var] : m_vars) {
        if (name.starts_with(prefix)) text += describe(var) + "\n";
    }
    for (const auto& [name, command] : m_commands) {
        if (name.starts_with(prefix)) text += std::format("{} - {}\n", name, command.description);
    }
    if (!text.empty()) text.pop_back();
    return text;
}

std::string CVarSystem::runStatement(std::span<const std::string> words, EVarSource source) {
    const std::string& name = words[0];
    if (const auto command = m_commands.find(name); command != m_commands.end()) {
        return command->second.command(words.subspan(1), command->second.user);
    }
    const auto found = m_vars.find(name);
    if (found == m_vars.end()) {
        return "unknown command or variable: " + name;
    }
    if (words.size() == 1) {
        return describe(found->second);
    }
    std::string value = words[1];
    for (const std::string& word : words.subspan(2)) {
        value += " " + word;
    }
    if (const auto result = store(found->second, VarValue_t{value}, source); !result) {
        return std::format("error: {}: {}", name, result.error());
    }
    return {};
}

std::string CVarSystem::execute(std::string_view line, EVarSource source) {
    std::string output;
    for (const std::vector<std::string>& words : tokenize(line)) {
        const std::string text = runStatement(words, source);
        if (!text.empty()) {
            output += (output.empty() ? "" : "\n") + text;
        }
    }
    return output;
}

std::vector<std::string> CVarSystem::complete(std::string_view prefix) const {
    std::vector<std::string> names;
    for (const auto& [name, var] : m_vars) {
        if (name.starts_with(prefix)) names.push_back(name);
    }
    for (const auto& [name, command] : m_commands) {
        if (name.starts_with(prefix)) names.push_back(name);
    }
    std::ranges::sort(names);
    return names;
}

// --- profiles ---

void CVarSystem::defineProfile(std::string_view name, std::string_view description, const VarProfile_t& values) {
    m_profiles[std::string{name}] = {.description = std::string{description}, .values = values};
}

bool CVarSystem::applyProfile(std::string_view name, EVarSource source) {
    const auto found = m_profiles.find(name);
    if (found == m_profiles.end()) {
        return false;
    }
    for (const auto& [variable, value] : found->second.values) {
        if (!defined(variable)) {
            // A profile may name variables of a module that is not bound yet: kept until it is.
            m_early[variable][static_cast<std::size_t>(source)] = value;
        } else if (const auto result = setString(variable, value, source); !result) {
            ZIGZAG_LOG_WARN("vars", "profile {}: {} = '{}' refused: {}", name, variable, value, result.error());
        }
    }
    return true;
}

std::vector<std::string> CVarSystem::profiles() const {
    std::vector<std::string> names;
    for (const auto& [name, profile] : m_profiles) {
        names.push_back(name);
    }
    return names;
}

// --- files and the command line ---

bool CVarSystem::readFile(const std::string& path, EVarSource source) {
    std::ifstream file(path);
    if (!file) {
        return false;
    }
    std::string line;
    while (std::getline(file, line)) {
        const std::string_view text = trim(line);
        if (text.empty() || text.starts_with('#')) {
            continue;
        }
        const auto space = text.find_first_of(" \t");
        std::string_view value = space == std::string_view::npos ? std::string_view{} : trim(text.substr(space));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        const std::string_view name = text.substr(0, space);
        if (const auto result = setString(name, value, source); !result) {
            ZIGZAG_LOG_WARN("vars", "{}: {} = '{}' refused: {}", path, name, value, result.error());
        }
    }
    return true;
}

bool CVarSystem::loadFile(const std::string& path, EVarSource source) {
    if (!readFile(path, source)) {
        return false;
    }
    std::erase_if(m_files, [&path](const File_t& file) { return file.path == path; });
    m_files.push_back({.path = path, .source = source, .modified = modifiedTime(path)});
    return true;
}

bool CVarSystem::reloadChangedFiles() {
    std::set<EVarSource> changed;
    for (const File_t& file : m_files) {
        if (modifiedTime(file.path) != file.modified) {
            changed.insert(file.source);
        }
    }
    // A line removed from the file must stop counting, so the whole layer is rebuilt from its files.
    for (const EVarSource source : changed) {
        clearSource(source);
        for (File_t& file : m_files) {
            if (file.source == source) {
                readFile(file.path, source);
                file.modified = modifiedTime(file.path);
            }
        }
    }
    return !changed.empty();
}

bool CVarSystem::saveArchive(const std::string& path) const {
    std::ofstream file(path, std::ios::trunc);
    for (const auto& [name, var] : m_vars) {
        if (hasFlag(var.desc.flags, EVarFlags::kArchive) && var.value != var.desc.defaultValue) {
            file << name << " \"" << toText(var.value) << "\"\n";
        }
    }
    return file.good();
}

std::size_t CVarSystem::applyLaunchArgs(std::span<const std::string> args) {
    std::size_t taken = 0;
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i].size() > 1 && args[i].starts_with('+')) {
            const std::string_view name = std::string_view{args[i]}.substr(1);
            if (const auto result = setString(name, args[i + 1], EVarSource::kLaunch); !result) {
                ZIGZAG_LOG_WARN("vars", "+{} {} refused: {}", name, args[i + 1], result.error());
            } else {
                ++taken;
            }
            ++i;
        }
    }
    return taken;
}

// --- cheats ---

void CVarSystem::setCheatsAllowed(bool allowed) {
    m_cheats = allowed;
    if (allowed) {
        return;
    }
    for (auto& [name, var] : m_vars) {
        if (hasFlag(var.desc.flags, EVarFlags::kCheat)) {
            for (const EVarSource source : {EVarSource::kConfig, EVarSource::kLaunch, EVarSource::kUser}) {
                var.layers[static_cast<std::size_t>(source)].reset();
            }
        }
    }
}

// --- replication. Wire: [u16 count] then per variable [u16 length][name][u16 length][value as text] ---

std::vector<uint8_t> CVarSystem::serializeReplicated(bool onlyChanged) {
    std::vector<uint8_t> body;
    std::size_t count = 0;
    for (auto& [name, var] : m_vars) {
        if (!hasFlag(var.desc.flags, EVarFlags::kReplicated)) {
            continue;
        }
        if (!onlyChanged || var.replicationDirty) {
            putText(body, name);
            putText(body, toText(var.value));
            ++count;
        }
        var.replicationDirty = false;
    }
    if (count == 0) {
        return {};
    }
    std::vector<uint8_t> bytes;
    putU16(bytes, count);
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}

bool CVarSystem::applyReplicated(std::span<const uint8_t> bytes) {
    const std::optional<uint16_t> count = takeU16(bytes);
    if (!count) {
        return false;
    }
    for (uint16_t i = 0; i < *count; ++i) {
        const std::optional<std::string> name = takeText(bytes);
        const std::optional<std::string> value = name ? takeText(bytes) : std::nullopt;
        if (!value) {
            return false;
        }
        if (const auto result = setString(*name, *value, EVarSource::kServer); !result) {
            ZIGZAG_LOG_WARN("vars", "server value {} = '{}' refused: {}", *name, *value, result.error());
        }
    }
    return true;
}

// --- factory ---

IVars* CVarsFactory::createVars() {
    m_sets.push_back(std::make_unique<CVarSystem>());
    return m_sets.back().get();
}

}  // namespace zigzag
