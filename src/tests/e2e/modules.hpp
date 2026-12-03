#pragma once

#include "engine/interface/i_log.hpp"
#include "engine/interface/module_loader.hpp"

#include <filesystem>
#include <string>

// End-to-end tests use the engine the way a host does: load the real DLLs from out/.../engine and talk to them only
// through their interfaces.
namespace zigzag::e2e {

// Called once by main(): where the engine DLLs are, and log.dll started like a host starts it.
void start(const std::filesystem::path& engineDir, const std::filesystem::path& logFile);

[[nodiscard]] ILog* log();
// threads.dll, started like a host starts it (startThreads) and bound to every module.
[[nodiscard]] IThreads* threads();
// files.dll, started like a host starts it (startFiles: every assets/ folder upward mounted) and bound to every module.
[[nodiscard]] IFiles* files();
[[nodiscard]] const std::filesystem::path& logFile();

// Loads the engine module on first use (it stays open until the process ends). Check factory() for failure.
[[nodiscard]] CModule& module(const std::string& name);

// Interface of an engine module, nullptr if the module or the interface is missing.
template <typename Interface>
[[nodiscard]] Interface* interfaceOf(const std::string& moduleName, const char* interfaceName) {
    return module(moduleName).getInterface<Interface>(interfaceName);
}

}  // namespace zigzag::e2e
