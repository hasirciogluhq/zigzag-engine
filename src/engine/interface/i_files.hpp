#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "engine/interface/i_compression.hpp"

namespace zigzag {

class IVars;

// files.dll interface: the virtual file system. Every file the engine reads goes through it.
//
// What it gives:
//   mounts     folders and pack files that together make one tree; a higher priority (or, at equal priority, a later
//              mount) shadows a lower one. A mount point puts a folder or pack under a sub path ("mods/castle").
//   packs      one archive file mounted like a folder (buildPack() makes one from folders; entries compressed through
//              the ICompression the host hands in with setCompression())
//   read       exists / find / read / readText / size / modified, and readAsync (a job; the result on the main thread)
//   write      one write root (saves, caches, config); write() goes through a temporary file and a rename
//   list       the files of a folder, merged across mounts
//   watch      watch(file or folder) + pump() + nextChange(watch): the one mechanism behind every hot reload
//
// find() returns a real path, so it returns nothing for a file inside a pack: code that only needs the bytes uses
// read() / readText(), which see pack entries exactly like folder files.
//
// Paths are always relative with '/'. Absolute paths, '\', ':', empty, '.' and '..' components are refused
// everywhere, so a document or a server message can never name a file outside the mounts.
//
// Like the log and the thread pool it reaches every module by itself: the host starts it once (startFiles,
// module_loader.hpp), CModule::load hands it to each module (BindFiles), and module code uses the helpers at the
// bottom of this header: files::find(), files::read(). Without files.dll the helpers walk up from the working
// directory to the first "assets/<relative>" that exists, so unit tests need no module.

using WatchId_t = uint32_t;  // 0 is invalid
using ReadResult_t = std::expected<std::vector<uint8_t>, std::string>;
using TextResult_t = std::expected<std::string, std::string>;
// The end of readAsync(), on the main thread.
using ReadDoneFn = void (*)(ReadResult_t& result, void* user);

struct MountOptions_t {
    int priority = 0;        // higher shadows lower; equal: the later mount shadows the earlier one
    std::string mountPoint;  // "" = the root; "mods/castle" = the folder's files appear under mods/castle/
};

struct Mount_t {
    std::filesystem::path folder;  // the folder or pack file, absolute, as mounted
    int priority = 0;
    std::string mountPoint;
    bool pack = false;  // folder is a pack file
};

// One folder that goes into a pack (a real path, not a mounted one).
struct PackSource_t {
    std::filesystem::path folder;
    std::string mountPoint;  // "" = the pack's root; "mods/castle" = the folder's files get that prefix in the pack
};

// buildPack(): what goes in and how it is stored. An entry that does not shrink is stored plain either way.
// A pattern without '/' is matched against the file name ("*.psd"), one with '/' against the whole path in the pack
// ("shaders/test_*"; '*' crosses '/').
struct PackOptions_t {
    std::optional<ECompression> codec = ECompression::kZstd;  // nullopt: every entry plain
    int level = kCompressionDefaultLevel;
    std::vector<std::string> include;  // empty: every file
    std::vector<std::string> exclude;  // wins over include
};

// One file in a pack.
struct PackFile_t {
    std::string path;
    uint64_t size = 0;                  // original
    uint64_t storedSize = 0;            // in the pack
    std::optional<ECompression> codec;  // nullopt: plain
};

enum class EFileChange : uint8_t { kAdded, kModified, kRemoved };

struct FileChange_t {
    WatchId_t watch = 0;
    std::string path;  // relative, the file that changed (inside the watched folder for a folder watch)
    EFileChange change = EFileChange::kModified;
};

class IFiles {
public:
    virtual ~IFiles() = default;

    // --- variables: fs_watch (bool, default on), fs_watch_interval (seconds between checks, default 0.5) ---
    virtual void bindVars(IVars* vars) = 0;

    // --- mounts (main thread) ---
    // A folder, or a pack file (recognised by its magic bytes). false: neither, a bad mount point, or a pack that is
    // corrupt, truncated, names an unsafe or duplicate path, or has compressed entries while no compression was
    // handed in. Mounting the same folder or pack at the same point again changes its priority.
    virtual bool mount(const std::filesystem::path& folder, const MountOptions_t& options = {}) = 0;
    // Removes every mount of that folder or pack. false: it was not mounted.
    virtual bool unmount(const std::filesystem::path& folder) = 0;
    // Highest priority first: the order files are searched in.
    [[nodiscard]] virtual std::vector<Mount_t> mounts() const = 0;
    // Every "assets/" folder from the working directory upward, the nearest with the highest priority (0, then
    // -1, -2, ...). Returns how many were mounted.
    virtual int mountAssetsUpward() = 0;

    // --- reading (any thread) ---
    [[nodiscard]] virtual bool exists(std::string_view relative) const = 0;
    // The real path of the file that wins, for libraries that insist on opening files themselves. Nothing when the
    // winner is a pack entry (it has no real path): use read() for bytes.
    [[nodiscard]] virtual std::optional<std::filesystem::path> find(std::string_view relative) const = 0;
    [[nodiscard]] virtual ReadResult_t read(std::string_view relative) const = 0;
    [[nodiscard]] virtual TextResult_t readText(std::string_view relative) const = 0;
    // A pack entry: its original (uncompressed) size, and the pack file's modification time.
    [[nodiscard]] virtual std::optional<uint64_t> size(std::string_view relative) const = 0;
    [[nodiscard]] virtual std::optional<std::filesystem::file_time_type> modified(std::string_view relative) const = 0;
    // Reads on a worker; done(result, user) runs on the main thread inside pumpMain(). Without threads.dll: now.
    virtual void readAsync(std::string_view relative, ReadDoneFn done, void* user) = 0;

    // --- writing (any thread) ---
    // Creates the folder. Files written land under it; it is not mounted for reading unless mounted too.
    virtual bool setWriteRoot(const std::filesystem::path& folder) = 0;
    [[nodiscard]] virtual std::filesystem::path writeRoot() const = 0;
    // Writes "<relative>.tmp" next to the target, then renames it over the target: a reader never sees half a file.
    virtual std::expected<void, std::string> write(std::string_view relative, std::span<const uint8_t> bytes) = 0;
    // Removes a file under the write root. false: refused or not there.
    virtual bool remove(std::string_view relative) = 0;

    // --- listing (any thread) ---
    // Relative paths of the files directly in folder ("" = the root), merged across mounts, sorted. pattern matches
    // the file name with '*' and '?' ("" = every file). A mount counts when folder lies at or inside its mount point.
    [[nodiscard]] virtual std::vector<std::string> list(std::string_view folder, std::string_view pattern = {}) const = 0;

    // --- packs ---
    // files.dll does not link compression.dll: the host hands it in (main thread; nullptr takes it away). Without it a
    // pack with compressed entries does not mount, reading a compressed entry fails and buildPack stores every entry
    // plain.
    virtual void setCompression(ICompression* compression) = 0;
    // Writes the files below the sources into one pack file, for shipping; of two sources with the same path the later
    // one wins. The same input gives the same bytes. Slow: call it from a tool or a job (tools/pack does). The pack is
    // written next to its target and renamed over it. Fails on an unreadable file, a file name that is not a safe path,
    // a pack inside a source folder, or when no file is left to pack.
    virtual std::expected<void, std::string> buildPack(std::span<const PackSource_t> sources, const std::filesystem::path& pack,
                                                       const PackOptions_t& options = {}) = 0;
    // The index of a pack file (it need not be mounted), sorted by path. An error: what mount() would refuse it for.
    [[nodiscard]] virtual std::expected<std::vector<PackFile_t>, std::string> packContents(const std::filesystem::path& pack) const = 0;
    // Reads every entry of a pack file and compares its checksum. Slow, like buildPack.
    [[nodiscard]] virtual std::expected<void, std::string> verifyPack(const std::filesystem::path& pack) const = 0;

    // --- watching (main thread) ---
    // A file, or a folder with everything below it. 0: refused path. Pack contents never change at run time: a watched
    // file that lives in a pack never reports a change, and a folder watch sees only folder files.
    [[nodiscard]] virtual WatchId_t watch(std::string_view relative) = 0;
    virtual void unwatch(WatchId_t watch) = 0;
    // Once per frame: every fs_watch_interval seconds the modification times are checked in a job, and the
    // differences become changes on the main thread. The first check after watch() only takes the starting state.
    virtual void pump() = 0;
    // The next change of one watch. Each watch has its own queue, so several owners (shaders, materials, layouts) can
    // watch the same files: a change stays queued until that watch's owner takes it (once) or the watch is removed.
    [[nodiscard]] virtual std::optional<FileChange_t> nextChange(WatchId_t watch) = 0;
};

inline constexpr char kFilesInterface[] = "Files001";

namespace files {

// One pointer per module (this header is embedded in each DLL; BindFiles sets each one).
inline IFiles* g_files = nullptr;

inline void bind(IFiles* files) {
    g_files = files;
}

[[nodiscard]] inline IFiles* get() {
    return g_files;
}

// Relative, '/' separated, no empty, '.' or '..' component, no '\' or ':' (no Windows drive or stream).
[[nodiscard]] inline bool isSafePath(std::string_view path) {
    if (path.empty() || path.find_first_of("\\:") != std::string_view::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const std::string_view part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        start = end + 1;
    }
    return true;
}

// '*' any run of characters, '?' one character. An empty pattern matches everything.
[[nodiscard]] inline bool matches(std::string_view pattern, std::string_view name) {
    if (pattern.empty()) {
        return true;
    }
    std::size_t p = 0;
    std::size_t n = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    while (n < name.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n])) {
            ++p;
            ++n;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = n;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

// The search without files.dll: the first "<dir>/assets/<relative>" file, dir = the working directory and upward.
[[nodiscard]] inline std::optional<std::filesystem::path> findUpward(std::string_view relative) {
    std::error_code error;
    std::filesystem::path dir = std::filesystem::current_path(error);
    while (!error && !dir.empty()) {
        const std::filesystem::path candidate = dir / "assets" / std::filesystem::path{relative};
        std::error_code missing;  // "not there" is an answer, not a reason to stop walking up
        if (std::filesystem::is_regular_file(candidate, missing)) {
            return candidate;
        }
        if (dir == dir.parent_path()) {
            break;
        }
        dir = dir.parent_path();
    }
    return std::nullopt;
}

// A whole file from a real path.
[[nodiscard]] inline ReadResult_t readFile(const std::filesystem::path& path) {
    std::error_code error;
    const uintmax_t size = std::filesystem::file_size(path, error);
    std::ifstream file(path, std::ios::binary);
    if (error || !file) {
        return std::unexpected("cannot open: " + path.generic_string());
    }
    std::vector<uint8_t> bytes(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        return std::unexpected("cannot read: " + path.generic_string());
    }
    return bytes;
}

[[nodiscard]] inline TextResult_t readTextFile(const std::filesystem::path& path) {
    ReadResult_t bytes = readFile(path);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    return std::string(bytes->begin(), bytes->end());
}

// The real path of a file, through files.dll when it is bound. Nothing for a file inside a pack: use read().
[[nodiscard]] inline std::optional<std::filesystem::path> find(std::string_view relative) {
    if (g_files != nullptr) {
        return g_files->find(relative);
    }
    if (!isSafePath(relative)) {
        return std::nullopt;
    }
    return findUpward(relative);
}

[[nodiscard]] inline bool exists(std::string_view relative) {
    if (g_files != nullptr) {
        return g_files->exists(relative);
    }
    return find(relative).has_value();
}

[[nodiscard]] inline ReadResult_t read(std::string_view relative) {
    if (g_files != nullptr) {
        return g_files->read(relative);
    }
    const std::optional<std::filesystem::path> path = find(relative);
    if (!path) {
        return std::unexpected("file not found: " + std::string{relative});
    }
    return readFile(*path);
}

[[nodiscard]] inline TextResult_t readText(std::string_view relative) {
    if (g_files != nullptr) {
        return g_files->readText(relative);
    }
    const std::optional<std::filesystem::path> path = find(relative);
    if (!path) {
        return std::unexpected("file not found: " + std::string{relative});
    }
    return readTextFile(*path);
}

}  // namespace files
}  // namespace zigzag
