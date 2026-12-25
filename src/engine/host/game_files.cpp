#include "engine/host/game_files.hpp"

#include "engine/interface/i_compression.hpp"

#include <algorithm>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

#if defined(_WIN32)
    #include <windows.h>
#elif defined(__APPLE__)
    #include <mach-o/dyld.h>
#endif

namespace zigzag {
namespace {

namespace fs = std::filesystem;

constexpr char kEnginePack[] = "engine.pack";
constexpr char kLooseList[] = "assets.mounts";

// The *.pack files directly in folder by name, engine.pack first. A missing folder has none.
std::vector<fs::path> packsIn(const fs::path& folder) {
    std::vector<fs::path> packs;
    std::error_code error;
    for (auto it = fs::directory_iterator(folder, error); !error && it != fs::directory_iterator(); it.increment(error)) {
        if (it->path().extension() == ".pack") {
            packs.push_back(it->path());
        }
    }
    std::ranges::sort(packs, {}, [](const fs::path& pack) { return std::pair{pack.filename() != kEnginePack, pack.filename()}; });
    return packs;
}

// One folder per line.
std::vector<fs::path> readLooseList(const fs::path& file) {
    std::vector<fs::path> folders;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        if (line.ends_with('\r')) {
            line.pop_back();
        }
        if (!line.empty()) {
            folders.emplace_back(line);
        }
    }
    return folders;
}

}  // namespace

fs::path executableDir() {
#if defined(_WIN32)
    std::wstring name(32768, L'\0');  // the longest path Windows has
    name.resize(GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size())));
    return fs::path{name}.parent_path();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string name(size, '\0');
    if (_NSGetExecutablePath(name.data(), &size) != 0) {
        return {};
    }
    std::error_code error;
    return fs::canonical(name.c_str(), error).parent_path();
#else
    std::error_code error;
    return fs::read_symlink("/proc/self/exe", error).parent_path();
#endif
}

GameFiles_t mountGameFiles(CHost& host, const GameFilesDesc_t& desc) {
    const fs::path dir = desc.dir.empty() ? executableDir() : desc.dir;
    std::vector<fs::path> found;
    for (const fs::path& folder : desc.packFolders) {
        const std::vector<fs::path> packs = packsIn(dir / folder);  // an absolute folder replaces dir
        found.insert(found.end(), packs.begin(), packs.end());
    }
    if (!found.empty()) {
        host.files()->setCompression(host.get<ICompression>("compression", kCompressionInterface));
    }
    for (const std::vector<fs::path>& folders : {desc.looseFolders, readLooseList(dir / kLooseList)}) {
        for (const fs::path& folder : folders) {
            found.push_back(dir / folder);
        }
    }

    GameFiles_t result;
    int priority = desc.priority;
    for (const fs::path& item : found) {
        const bool mounted = host.files()->mount(item, {.priority = priority++});  // logs why when it refuses
        (mounted ? result.mounted : result.refused).push_back(item);
    }
    return result;
}

}  // namespace zigzag
