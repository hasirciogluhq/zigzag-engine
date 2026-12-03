#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace zigzag {

// vars.dll interface: typed, validated settings ("console variables") and console commands.
//
// What is different from one global string table:
//  - A variable has a type, a default, an optional range or list of choices and a description. Bad values are refused.
//  - Sets are instances (IVarsFactory): a client and a server in one process each have their own.
//  - A value has layers (EVarSource). The highest layer that is set wins, and info() tells which one that is.
//  - set() only records the request; commit() applies everything at once (call it at the start of a tick), so a
//    value never changes in the middle of a frame.
//  - Engine modules define their own variables when they are handed an IVars; a game defines its own the same way.

using VarValue_t = std::variant<bool, int, float, std::string>;
enum class EVarType : uint8_t { kBool, kInt, kFloat, kString };  // same order as VarValue_t

// Lowest to highest priority.
enum class EVarSource : uint8_t {
    kDefault,  // the value in the definition
    kConfig,   // a settings file
    kLaunch,   // the command line ("+name value")
    kUser,     // console, settings menu, code at runtime
    kServer,   // forced by the server (kReplicated variables on a client)
};
inline constexpr std::size_t kVarSourceCount = 5;

enum class EVarFlags : uint8_t {
    kNone = 0,
    kArchive = 1 << 0,     // written by saveArchive() when it differs from the default
    kReplicated = 1 << 1,  // the server's value is sent to clients and wins there
    kCheat = 1 << 2,       // config / launch / user may change it only while cheats are allowed
    kLatched = 1 << 3,     // a new value waits for commitLatched() (things that need a restart or a map change)
    kReadOnly = 1 << 4,    // only code may change it, by setting the kDefault layer
};
[[nodiscard]] constexpr EVarFlags operator|(EVarFlags a, EVarFlags b) {
    return static_cast<EVarFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
[[nodiscard]] constexpr bool hasFlag(EVarFlags flags, EVarFlags flag) {
    return (static_cast<uint8_t>(flags) & static_cast<uint8_t>(flag)) != 0;
}

struct VarDesc_t {
    std::string name;  // no spaces; by convention lowercase with a group prefix: "net_interp_delay", "r_vsync"
    std::string description;
    VarValue_t defaultValue{false};  // also fixes the type
    EVarFlags flags = EVarFlags::kNone;
    std::optional<float> minimum;      // numbers only
    std::optional<float> maximum;
    std::vector<std::string> choices;  // strings only: the allowed values (empty = anything)
};

struct VarInfo_t {
    VarDesc_t desc;
    VarValue_t value;                         // the committed value
    EVarSource source = EVarSource::kDefault;  // the layer it comes from
    bool latchedPending = false;              // a kLatched variable has a new value waiting
};

struct VarChange_t {
    std::string_view name;
    const VarValue_t* oldValue = nullptr;
    const VarValue_t* value = nullptr;
    EVarSource source = EVarSource::kDefault;
};
// Called from commit() / commitLatched(), after the value changed.
using VarChangeFn = void (*)(const VarChange_t& change, void* user);
// A console command: gets the words after its name, returns the text to show.
using VarCommandFn = std::string (*)(std::span<const std::string> args, void* user);

using VarProfile_t = std::vector<std::pair<std::string, std::string>>;  // name -> value as text

class IVars {
public:
    virtual ~IVars() = default;

    // --- variables ---
    // false: bad description, or the name exists with another type. Defining the same variable again is fine
    // (two modules sharing one IVars). Values set before the definition (a config file read early) are picked up here.
    virtual bool define(const VarDesc_t& desc) = 0;
    [[nodiscard]] virtual bool defined(std::string_view name) const = 0;

    // Records a value for one layer; it applies at the next commit(). The error says why it was refused
    // (unknown name, wrong type, out of range, cheat, read-only). Text for a bool: 1/0, true/false, on/off, yes/no.
    // For kConfig / kLaunch / kServer an unknown name is kept and applied when the variable is defined.
    virtual std::expected<void, std::string> set(std::string_view name, const VarValue_t& value, EVarSource source = EVarSource::kUser) = 0;
    virtual std::expected<void, std::string> setString(std::string_view name, std::string_view text,
                                                       EVarSource source = EVarSource::kUser) = 0;
    // Removes a layer's value (the next lower layer shows through). kDefault cannot be cleared.
    virtual void clear(std::string_view name, EVarSource source) = 0;
    virtual void clearSource(EVarSource source) = 0;

    // Applies recorded values and calls the change callbacks. Returns how many variables changed.
    virtual std::size_t commit() = 0;
    // The same, including kLatched variables.
    virtual std::size_t commitLatched() = 0;

    // Committed values, converted to the asked type. An unknown name gives false / 0 / "".
    [[nodiscard]] virtual bool getBool(std::string_view name) const = 0;
    [[nodiscard]] virtual int getInt(std::string_view name) const = 0;
    [[nodiscard]] virtual float getFloat(std::string_view name) const = 0;
    [[nodiscard]] virtual std::string getString(std::string_view name) const = 0;

    [[nodiscard]] virtual std::optional<VarInfo_t> info(std::string_view name) const = 0;
    // Sorted by name. Everything a settings screen or a debug panel needs is in VarInfo_t.
    [[nodiscard]] virtual std::vector<VarInfo_t> list(std::string_view prefix = {}) const = 0;

    // name "" = every variable.
    virtual void onChange(std::string_view name, VarChangeFn callback, void* user) = 0;
    virtual void removeOnChange(VarChangeFn callback, void* user) = 0;

    // --- console ---
    virtual bool defineCommand(std::string_view name, std::string_view description, VarCommandFn command, void* user) = 0;
    // Runs a console line: `name` shows a variable, `name value` sets it, `command args...` runs a command;
    // `;` separates statements and "double quotes" keep spaces. Built in: help [prefix], reset <name>, profile [name].
    // Returns what a console would print.
    virtual std::string execute(std::string_view line, EVarSource source = EVarSource::kUser) = 0;
    // Variable and command names that start with the prefix, sorted (console completion).
    [[nodiscard]] virtual std::vector<std::string> complete(std::string_view prefix) const = 0;

    // --- profiles: a named group of values set together ---
    virtual void defineProfile(std::string_view name, std::string_view description, const VarProfile_t& values) = 0;
    virtual bool applyProfile(std::string_view name, EVarSource source = EVarSource::kUser) = 0;
    [[nodiscard]] virtual std::vector<std::string> profiles() const = 0;

    // --- files and the command line ---
    // "name value" lines, '#' comments. The file is remembered for reloadChangedFiles(). false: no such file.
    virtual bool loadFile(const std::string& path, EVarSource source = EVarSource::kConfig) = 0;
    // Reloads the files that changed on disk since they were read. true: something was reloaded (then commit()).
    virtual bool reloadChangedFiles() = 0;
    // Writes kArchive variables that differ from their default.
    virtual bool saveArchive(const std::string& path) const = 0;
    // Reads "+name value" pairs into kLaunch and ignores every other argument. Returns how many it took.
    virtual std::size_t applyLaunchArgs(std::span<const std::string> args) = 0;

    // --- cheats ---
    // Turning this off drops the config / launch / user values of kCheat variables.
    virtual void setCheatsAllowed(bool allowed) = 0;
    [[nodiscard]] virtual bool cheatsAllowed() const = 0;

    // --- replication of kReplicated variables (the bytes travel however the user likes) ---
    // Server: every kReplicated variable, or only those that changed since the last call.
    [[nodiscard]] virtual std::vector<uint8_t> serializeReplicated(bool onlyChanged) = 0;
    // Client: puts them in the kServer layer. false: malformed bytes.
    virtual bool applyReplicated(std::span<const uint8_t> bytes) = 0;
};

// One instance per user; the factory owns them until the module exits.
class IVarsFactory {
public:
    virtual ~IVarsFactory() = default;
    [[nodiscard]] virtual IVars* createVars() = 0;
};

inline constexpr char kVarsFactoryInterface[] = "VarsFactory001";

}  // namespace zigzag
