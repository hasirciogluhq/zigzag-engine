#include "engine/files/api.hpp"
#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <utility>

namespace zigzag {
namespace {

namespace fs = std::filesystem;

// --- pack files (format: docs/files.md) ---
//
//   header  "ZZPK", u32 version
//   entries the stored bytes of each file, back to back
//   index   u32 count, then per entry: u16 path length, path, u64 offset, u64 stored size, u64 original size,
//           u8 codec (0 plain, 1 + ECompression), u64 FNV-1a 64 of the original bytes
//   footer  "ZZPK", u32 version, u64 index offset, u64 index size, u64 FNV-1a 64 of the index
// Every number is little-endian.

constexpr std::array<uint8_t, 4> kPackMagic{'Z', 'Z', 'P', 'K'};
constexpr uint32_t kPackVersion = 1;
constexpr uint64_t kPackHeaderSize = 8;
constexpr uint64_t kPackFooterSize = 32;
constexpr uint8_t kCodecPlain = 0;
constexpr uint8_t kCodecLast = static_cast<uint8_t>(ECompression::kBrotli) + 1;

struct PackEntry_t {
    uint64_t offset = 0;
    uint64_t storedSize = 0;
    uint64_t originalSize = 0;
    uint8_t codec = kCodecPlain;
    uint64_t checksum = 0;
};

// An opened pack: only its index lives in memory; entries are read from the file when asked for.
struct Pack_t {
    fs::path file;
    fs::file_time_type modified;
    std::map<std::string, PackEntry_t, std::less<>> entries;  // path inside the pack -> entry
};

// FNV-1a 64: detects corruption, nothing more (not a security measure).
uint64_t fnv1a(std::span<const uint8_t> bytes) {
    uint64_t hash = 14695981039346656037ull;
    for (const uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

void putNumber(std::vector<uint8_t>& out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}

void putMagic(std::vector<uint8_t>& out) {
    out.insert(out.end(), kPackMagic.begin(), kPackMagic.end());
    putNumber(out, kPackVersion, 4);
}

// Reads little-endian numbers from bytes; once a read runs past the end, ok stays false and every read gives 0.
struct Cursor_t {
    std::span<const uint8_t> bytes;
    std::size_t at = 0;
    bool ok = true;
};

uint64_t takeNumber(Cursor_t& cursor, int bytes) {
    if (!cursor.ok || cursor.bytes.size() - cursor.at < static_cast<std::size_t>(bytes)) {
        cursor.ok = false;
        return 0;
    }
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) {
        value |= static_cast<uint64_t>(cursor.bytes[cursor.at++]) << (8 * i);
    }
    return value;
}

std::string takeText(Cursor_t& cursor, std::size_t size) {
    if (!cursor.ok || cursor.bytes.size() - cursor.at < size) {
        cursor.ok = false;
        return {};
    }
    std::string text(reinterpret_cast<const char*>(cursor.bytes.data() + cursor.at), size);
    cursor.at += size;
    return text;
}

bool takeMagic(Cursor_t& cursor) {
    for (const uint8_t byte : kPackMagic) {
        if (takeNumber(cursor, 1) != byte) {
            return false;
        }
    }
    return takeNumber(cursor, 4) == kPackVersion && cursor.ok;
}

// size bytes at offset of an open file.
std::optional<std::vector<uint8_t>> readAt(std::ifstream& file, uint64_t offset, uint64_t size) {
    std::vector<uint8_t> bytes(static_cast<std::size_t>(size));
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        return std::nullopt;
    }
    return bytes;
}

// True when the file starts with the pack magic.
bool isPackFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    const std::optional<std::vector<uint8_t>> head = readAt(file, 0, kPackHeaderSize);
    Cursor_t cursor{.bytes = head ? std::span<const uint8_t>{*head} : std::span<const uint8_t>{}};
    return head && takeMagic(cursor);
}

// One index entry, checked against the pack: a safe, new path and bytes that lie between the header and the index.
std::expected<void, std::string> addEntry(Pack_t& pack, Cursor_t& cursor, uint64_t indexOffset, bool canDecompress) {
    const std::string path = takeText(cursor, static_cast<std::size_t>(takeNumber(cursor, 2)));
    const PackEntry_t entry{.offset = takeNumber(cursor, 8),
                            .storedSize = takeNumber(cursor, 8),
                            .originalSize = takeNumber(cursor, 8),
                            .codec = static_cast<uint8_t>(takeNumber(cursor, 1)),
                            .checksum = takeNumber(cursor, 8)};
    if (!cursor.ok) {
        return std::unexpected(std::string{"the index stops early"});
    }
    if (!files::isSafePath(path)) {
        return std::unexpected("unsafe path in the index: '" + path + "'");
    }
    if (entry.offset < kPackHeaderSize || entry.storedSize > indexOffset || entry.offset > indexOffset - entry.storedSize) {
        return std::unexpected("entry past the end: " + path);
    }
    if (entry.codec > kCodecLast || (entry.codec == kCodecPlain && entry.storedSize != entry.originalSize)) {
        return std::unexpected("bad codec or size: " + path);
    }
    if (entry.codec != kCodecPlain && !canDecompress) {
        return std::unexpected("compressed entries and no compression handed in (setCompression)");
    }
    if (!pack.entries.emplace(path, entry).second) {
        return std::unexpected("duplicate path in the index: " + path);
    }
    return {};
}

// Reads and checks the footer and the index; the entries stay in the file.
std::expected<std::shared_ptr<const Pack_t>, std::string> openPack(const fs::path& path, bool canDecompress) {
    std::error_code error;
    const uint64_t size = fs::file_size(path, error);
    std::ifstream file(path, std::ios::binary);
    if (error || !file) {
        return std::unexpected(std::string{"cannot open"});
    }
    if (size < kPackHeaderSize + kPackFooterSize) {
        return std::unexpected(std::string{"truncated"});
    }
    const std::optional<std::vector<uint8_t>> footer = readAt(file, size - kPackFooterSize, kPackFooterSize);
    Cursor_t tail{.bytes = footer ? std::span<const uint8_t>{*footer} : std::span<const uint8_t>{}};
    if (!footer || !takeMagic(tail)) {
        return std::unexpected(std::string{"no footer (truncated or corrupt)"});
    }
    const uint64_t indexOffset = takeNumber(tail, 8);
    const uint64_t indexSize = takeNumber(tail, 8);
    const uint64_t indexChecksum = takeNumber(tail, 8);
    if (indexOffset < kPackHeaderSize || indexSize > size - kPackFooterSize || indexOffset != size - kPackFooterSize - indexSize) {
        return std::unexpected(std::string{"the footer does not match the file size"});
    }
    const std::optional<std::vector<uint8_t>> index = readAt(file, indexOffset, indexSize);
    if (!index || fnv1a(*index) != indexChecksum) {
        return std::unexpected(std::string{"corrupt index"});
    }

    auto pack = std::make_shared<Pack_t>();
    pack->file = path;
    pack->modified = fs::last_write_time(path, error);
    Cursor_t cursor{.bytes = *index};
    const uint64_t count = takeNumber(cursor, 4);
    for (uint64_t i = 0; i < count && cursor.ok; ++i) {
        if (auto added = addEntry(*pack, cursor, indexOffset, canDecompress); !added) {
            return std::unexpected(added.error());
        }
    }
    if (!cursor.ok || cursor.at != index->size()) {
        return std::unexpected(std::string{"corrupt index"});
    }
    return pack;
}

// One entry, read from the pack file and checked against its checksum.
ReadResult_t readEntry(const Pack_t& pack, const PackEntry_t& entry, std::string_view relative, const ICompression* compression) {
    const std::string where = pack.file.generic_string() + ": " + std::string{relative} + ": ";
    std::ifstream file(pack.file, std::ios::binary);
    std::optional<std::vector<uint8_t>> stored = file ? readAt(file, entry.offset, entry.storedSize) : std::nullopt;
    if (!stored) {
        return std::unexpected(where + "cannot read (truncated pack)");
    }
    std::vector<uint8_t> bytes;
    if (entry.codec == kCodecPlain) {
        bytes = std::move(*stored);
    } else if (compression == nullptr) {
        return std::unexpected(where + "compressed and no compression handed in (setCompression)");
    } else {
        const auto codec = static_cast<ECompression>(entry.codec - 1);
        CompressionResult_t unpacked = compression->decompress(codec, *stored, static_cast<std::size_t>(entry.originalSize));
        if (!unpacked) {
            return std::unexpected(where + "corrupt: " + unpacked.error());
        }
        bytes = std::move(*unpacked);
    }
    if (bytes.size() != entry.originalSize || fnv1a(bytes) != entry.checksum) {
        return std::unexpected(where + "checksum mismatch (corrupt)");
    }
    return bytes;
}

using Packables_t = std::map<std::string, fs::path>;  // path in the pack -> real file; the map's order is the pack's

bool matchesAny(const std::vector<std::string>& patterns, std::string_view path) {
    const std::string_view name = path.substr(path.rfind('/') + 1);  // npos + 1 = 0: the whole path
    return std::ranges::any_of(patterns, [&](const std::string& pattern) {
        return files::matches(pattern, pattern.contains('/') ? path : name);
    });
}

// Adds the files below one source that the patterns let through; a path that is already there is replaced.
std::expected<void, std::string> addPackables(Packables_t& found, const PackSource_t& source, const PackOptions_t& options) {
    const std::string prefix = source.mountPoint.empty() ? std::string{} : source.mountPoint + "/";
    std::error_code error;
    for (auto it = fs::recursive_directory_iterator(source.folder, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError)) {
            continue;
        }
        const std::string relative = prefix + it->path().lexically_relative(source.folder).generic_string();
        if ((!options.include.empty() && !matchesAny(options.include, relative)) || matchesAny(options.exclude, relative)) {
            continue;
        }
        if (!files::isSafePath(relative) || relative.size() > 0xFFFF) {
            return std::unexpected("not a safe path: " + relative);
        }
        found[relative] = it->path();
    }
    if (error) {
        return std::unexpected("cannot walk " + source.folder.generic_string() + ": " + error.message());
    }
    return {};
}

// Writes one file of the pack: compressed when that shrinks it. Adds its index record.
std::expected<void, std::string> writeEntry(std::ofstream& out, uint64_t& offset, std::vector<uint8_t>& index, const std::string& relative,
                                            const fs::path& file, const ICompression* compression, const PackOptions_t& options) {
    ReadResult_t original = files::readFile(file);
    if (!original) {
        return std::unexpected(original.error());
    }
    std::vector<uint8_t> stored;
    uint8_t codec = kCodecPlain;
    if (compression != nullptr && options.codec) {
        CompressionResult_t packed = compression->compress(*options.codec, *original, options.level);
        if (!packed) {
            return std::unexpected(relative + ": " + packed.error());
        }
        if (packed->size() < original->size()) {
            stored = std::move(*packed);
            codec = static_cast<uint8_t>(static_cast<int>(*options.codec) + 1);
        }
    }
    const std::vector<uint8_t>& bytes = codec == kCodecPlain ? *original : stored;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

    putNumber(index, relative.size(), 2);
    index.insert(index.end(), relative.begin(), relative.end());
    putNumber(index, offset, 8);
    putNumber(index, bytes.size(), 8);
    putNumber(index, original->size(), 8);
    putNumber(index, codec, 1);
    putNumber(index, fnv1a(*original), 8);
    offset += bytes.size();
    return {};
}

// The whole pack into temp: header, entries, index, footer.
std::expected<void, std::string> writePack(const Packables_t& packables, const fs::path& temp, const ICompression* compression,
                                           const PackOptions_t& options) {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    std::vector<uint8_t> header;
    putMagic(header);
    out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));

    uint64_t offset = kPackHeaderSize;
    std::vector<uint8_t> index;
    putNumber(index, packables.size(), 4);
    for (const auto& [relative, file] : packables) {
        if (auto written = writeEntry(out, offset, index, relative, file, compression, options); !written) {
            return written;
        }
        if (!out) {
            return std::unexpected("cannot write: " + temp.generic_string());
        }
    }
    std::vector<uint8_t> footer;
    putMagic(footer);
    putNumber(footer, offset, 8);
    putNumber(footer, index.size(), 8);
    putNumber(footer, fnv1a(index), 8);
    out.write(reinterpret_cast<const char*>(index.data()), static_cast<std::streamsize>(index.size()));
    out.write(reinterpret_cast<const char*>(footer.data()), static_cast<std::streamsize>(footer.size()));
    out.close();
    if (!out) {
        return std::unexpected("cannot write: " + temp.generic_string());
    }
    return {};
}

// --- mounts ---

// A mount and, for a pack, its index.
struct Source_t {
    Mount_t mount;
    std::shared_ptr<const Pack_t> pack;
};

// Where a lookup landed: a real file, or an entry of a pack (kept alive by pack).
struct Hit_t {
    fs::path file;
    std::shared_ptr<const Pack_t> pack;
    const PackEntry_t* entry = nullptr;
};

// What a check compares: a file changed when either differs.
struct Stamp_t {
    fs::file_time_type time;
    uintmax_t size = 0;
    bool operator==(const Stamp_t&) const = default;
};
using Snapshot_t = std::map<std::string, Stamp_t>;  // relative path -> stamp
using CheckResults_t = std::vector<std::pair<WatchId_t, Snapshot_t>>;

struct Watch_t {
    WatchId_t id = 0;
    std::string path;
    Snapshot_t snapshot;
    bool started = false;              // a first check took the starting state
    std::deque<FileChange_t> changes;  // waiting for this watch's owner
};

// Holds a read/write mutex for writing. A null mutex (no threads.dll, so no other thread) locks nothing.
class CWriteLock {
public:
    explicit CWriteLock(ISharedMutex* mutex) : m_mutex(mutex) {
        if (m_mutex != nullptr) m_mutex->lock();
    }
    ~CWriteLock() {
        if (m_mutex != nullptr) m_mutex->unlock();
    }
    CWriteLock(const CWriteLock&) = delete;
    CWriteLock& operator=(const CWriteLock&) = delete;

private:
    ISharedMutex* m_mutex;
};

// The part of relative ("" = the root) inside one mount ("" = the mount's root); nothing when the mount does not
// cover it.
std::optional<std::string_view> insideMount(const Mount_t& mount, std::string_view relative) {
    const std::string_view point = mount.mountPoint;
    if (point.empty()) {
        return relative;
    }
    if (relative == point) {
        return std::string_view{};
    }
    if (relative.size() > point.size() && relative.starts_with(point) && relative[point.size()] == '/') {
        return relative.substr(point.size() + 1);
    }
    return std::nullopt;
}

// The file of the first mount (highest priority) that has it.
std::optional<Hit_t> locate(const std::vector<Source_t>& sources, std::string_view relative) {
    if (!files::isSafePath(relative)) {
        return std::nullopt;
    }
    for (const Source_t& source : sources) {
        const std::optional<std::string_view> inner = insideMount(source.mount, relative);
        if (!inner || inner->empty()) {
            continue;
        }
        if (source.pack) {
            if (const auto entry = source.pack->entries.find(*inner); entry != source.pack->entries.end()) {
                return Hit_t{.file = source.pack->file, .pack = source.pack, .entry = &entry->second};
            }
            continue;
        }
        const fs::path path = source.mount.folder / fs::path{*inner};
        std::error_code error;
        if (fs::is_regular_file(path, error)) {
            return Hit_t{.file = path};
        }
    }
    return std::nullopt;
}

// The entries of a pack in inner ("" = its root; below it when recursive) whose name matches, added under prefix.
void collectPack(const Pack_t& pack, std::string_view inner, const std::string& prefix, bool recursive, std::string_view pattern,
                 Snapshot_t& found) {
    const std::string start = inner.empty() ? std::string{} : std::string{inner} + "/";
    for (auto it = pack.entries.lower_bound(start); it != pack.entries.end() && it->first.starts_with(start); ++it) {
        const std::string_view rest = std::string_view{it->first}.substr(start.size());
        const std::size_t slash = rest.rfind('/');
        if (!recursive && slash != std::string_view::npos) {
            continue;
        }
        if (!files::matches(pattern, slash == std::string_view::npos ? rest : rest.substr(slash + 1))) {
            continue;
        }
        found.try_emplace(prefix + std::string{rest}, Stamp_t{.time = pack.modified, .size = it->second.originalSize});
    }
}

// The files in folder (and below it when recursive) whose name matches, merged across mounts: the first mount to
// have a path wins. Packs only when withPacks.
Snapshot_t collect(const std::vector<Source_t>& sources, std::string_view folder, bool recursive, std::string_view pattern, bool withPacks) {
    Snapshot_t found;
    const std::string prefix = folder.empty() ? std::string{} : std::string{folder} + "/";
    for (const Source_t& source : sources) {
        const std::optional<std::string_view> inner = insideMount(source.mount, folder);
        if (!inner) {
            continue;
        }
        if (source.pack) {
            if (withPacks) {
                collectPack(*source.pack, *inner, prefix, recursive, pattern, found);
            }
            continue;
        }
        const fs::path dir = inner->empty() ? source.mount.folder : source.mount.folder / fs::path{*inner};
        std::error_code error;
        if (!fs::is_directory(dir, error)) {
            continue;
        }
        for (auto it = fs::recursive_directory_iterator(dir, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
            std::error_code entryError;
            if (it->is_directory(entryError)) {
                if (!recursive) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(entryError) || !files::matches(pattern, it->path().filename().string())) {
                continue;
            }
            const Stamp_t stamp{.time = it->last_write_time(entryError), .size = it->file_size(entryError)};
            found.try_emplace(prefix + it->path().lexically_relative(dir).generic_string(), stamp);
        }
    }
    return found;
}

// The state of one watch: the file, or every folder file below the folder. Pack contents never change: a file that
// lives in a pack has no state to compare, and a folder watch leaves packs out.
Snapshot_t snapshotOf(const std::vector<Source_t>& sources, const std::string& path) {
    if (const std::optional<Hit_t> hit = locate(sources, path)) {
        if (hit->pack) {
            return {};
        }
        std::error_code error;
        Snapshot_t snapshot;
        snapshot.emplace(path, Stamp_t{.time = fs::last_write_time(hit->file, error), .size = fs::file_size(hit->file, error)});
        return snapshot;
    }
    return collect(sources, path, true, {}, false);
}

std::string refused(std::string_view relative) {
    return files::isSafePath(relative) ? "file not found: " + std::string{relative} : "refused path: " + std::string{relative};
}

// Files001.
class CFiles final : public IFiles {
public:
    // Created at the first CreateInterface, after CModule::load bound the thread pool.
    CFiles() {
        if (IThreads* threads = threading::get()) {
            m_lock = threads->createSharedMutex();
        }
    }

    void bindVars(IVars* vars) override {
        m_vars = vars;
        if (vars == nullptr) {
            return;
        }
        vars->define({.name = "fs_watch", .description = "check watched files for changes (hot reload)", .defaultValue = true});
        vars->define({.name = "fs_watch_interval", .description = "seconds between two checks of the watched files",
                      .defaultValue = 0.5f, .minimum = 0.0f, .maximum = 60.0f});
    }

    // --- mounts ---

    bool mount(const fs::path& folder, const MountOptions_t& options) override {
        if (!options.mountPoint.empty() && !files::isSafePath(options.mountPoint)) {
            ZIGZAG_LOG_WARN("files", "cannot mount {}: bad mount point '{}'", folder.generic_string(), options.mountPoint);
            return false;
        }
        std::error_code error;
        const fs::path real = fs::weakly_canonical(folder, error);
        Source_t source{.mount = {.folder = real, .priority = options.priority, .mountPoint = options.mountPoint}};
        const bool isFolder = !error && fs::is_directory(real, error);
        if (!isFolder && (error || !isPackFile(real))) {
            ZIGZAG_LOG_WARN("files", "cannot mount {}: not a folder or a pack file", folder.generic_string());
            return false;
        }
        if (!isFolder) {
            auto pack = openPack(real, m_compression.load() != nullptr);
            if (!pack) {
                ZIGZAG_LOG_WARN("files", "cannot mount pack {}: {}", folder.generic_string(), pack.error());
                return false;
            }
            source.pack = std::move(*pack);
            source.mount.pack = true;
        }
        {
            const CWriteLock lock{m_lock};
            std::erase_if(m_sources, [&](const Source_t& item) { return item.mount.folder == real && item.mount.mountPoint == options.mountPoint; });
            // In front, then a stable sort: at equal priority the newest mount comes first.
            m_sources.insert(m_sources.begin(), std::move(source));
            std::ranges::stable_sort(m_sources, std::ranges::greater{}, [](const Source_t& item) { return item.mount.priority; });
        }
        ZIGZAG_LOG_INFO("files", "mounted {} at /{} (priority {})", real.generic_string(), options.mountPoint, options.priority);
        return true;
    }

    bool unmount(const fs::path& folder) override {
        std::error_code error;
        const fs::path real = fs::weakly_canonical(folder, error);
        const CWriteLock lock{m_lock};
        return std::erase_if(m_sources, [&](const Source_t& item) { return item.mount.folder == real; }) > 0;
    }

    [[nodiscard]] std::vector<Mount_t> mounts() const override {
        const threading::CSharedLock lock{m_lock};
        std::vector<Mount_t> result;
        for (const Source_t& source : m_sources) {
            result.push_back(source.mount);
        }
        return result;
    }

    int mountAssetsUpward() override {
        std::error_code error;
        fs::path dir = fs::current_path(error);
        int count = 0;
        while (!error && !dir.empty()) {
            std::error_code folderError;
            if (fs::is_directory(dir / "assets", folderError) && mount(dir / "assets", MountOptions_t{.priority = -count})) {
                ++count;
            }
            if (dir == dir.parent_path()) {
                break;
            }
            dir = dir.parent_path();
        }
        return count;
    }

    // --- reading ---

    [[nodiscard]] bool exists(std::string_view relative) const override { return locate(sources(), relative).has_value(); }

    [[nodiscard]] std::optional<fs::path> find(std::string_view relative) const override {
        const std::optional<Hit_t> hit = locate(sources(), relative);
        if (!hit || hit->pack) {
            return std::nullopt;  // a pack entry has no real path
        }
        return hit->file;
    }

    [[nodiscard]] ReadResult_t read(std::string_view relative) const override {
        const std::optional<Hit_t> hit = locate(sources(), relative);
        if (!hit) {
            return std::unexpected(refused(relative));
        }
        if (hit->pack) {
            return readEntry(*hit->pack, *hit->entry, relative, m_compression.load());
        }
        return files::readFile(hit->file);
    }

    [[nodiscard]] TextResult_t readText(std::string_view relative) const override {
        ReadResult_t bytes = read(relative);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        return std::string(bytes->begin(), bytes->end());
    }

    [[nodiscard]] std::optional<uint64_t> size(std::string_view relative) const override {
        const std::optional<Hit_t> hit = locate(sources(), relative);
        if (hit && hit->pack) {
            return hit->entry->originalSize;
        }
        std::error_code error;
        const uintmax_t bytes = hit ? fs::file_size(hit->file, error) : 0;
        if (!hit || error) {
            return std::nullopt;
        }
        return static_cast<uint64_t>(bytes);
    }

    [[nodiscard]] std::optional<fs::file_time_type> modified(std::string_view relative) const override {
        const std::optional<Hit_t> hit = locate(sources(), relative);
        if (hit && hit->pack) {
            return hit->pack->modified;
        }
        std::error_code error;
        const fs::file_time_type time = hit ? fs::last_write_time(hit->file, error) : fs::file_time_type{};
        if (!hit || error) {
            return std::nullopt;
        }
        return time;
    }

    void readAsync(std::string_view relative, ReadDoneFn done, void* user) override {
        if (done == nullptr) {
            return;
        }
        auto result = std::make_shared<ReadResult_t>();
        threading::runThen([this, path = std::string{relative}, result] { *result = read(path); },
                           [done, user, result] { done(*result, user); });
    }

    // --- writing ---

    bool setWriteRoot(const fs::path& folder) override {
        std::error_code error;
        fs::create_directories(folder, error);
        const fs::path real = fs::weakly_canonical(folder, error);
        if (error || !fs::is_directory(real, error)) {
            ZIGZAG_LOG_WARN("files", "cannot use {} as the write root", folder.generic_string());
            return false;
        }
        const CWriteLock lock{m_lock};
        m_writeRoot = real;
        return true;
    }

    [[nodiscard]] fs::path writeRoot() const override {
        const threading::CSharedLock lock{m_lock};
        return m_writeRoot;
    }

    std::expected<void, std::string> write(std::string_view relative, std::span<const uint8_t> bytes) override {
        if (!files::isSafePath(relative)) {
            return std::unexpected("refused path: " + std::string{relative});
        }
        const fs::path root = writeRoot();
        if (root.empty()) {
            return std::unexpected(std::string{"no write root"});
        }
        const fs::path target = root / fs::path{relative};
        fs::path temp = target;
        temp += ".tmp";
        std::error_code error;
        fs::create_directories(target.parent_path(), error);
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (!out) {
                fs::remove(temp, error);
                return std::unexpected("cannot write: " + temp.generic_string());
            }
        }
        fs::rename(temp, target, error);
        if (error) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return std::unexpected("cannot replace " + target.generic_string() + ": " + error.message());
        }
        return {};
    }

    bool remove(std::string_view relative) override {
        const fs::path root = writeRoot();
        if (!files::isSafePath(relative) || root.empty()) {
            return false;
        }
        std::error_code error;
        return fs::remove(root / fs::path{relative}, error);
    }

    // --- listing ---

    [[nodiscard]] std::vector<std::string> list(std::string_view folder, std::string_view pattern) const override {
        if (!folder.empty() && !files::isSafePath(folder)) {
            return {};
        }
        std::vector<std::string> names;
        for (const auto& entry : collect(sources(), folder, false, pattern, true)) {
            names.push_back(entry.first);
        }
        return names;
    }

    // --- packs ---

    void setCompression(ICompression* compression) override { m_compression.store(compression); }

    std::expected<void, std::string> buildPack(std::span<const PackSource_t> sources, const fs::path& pack, const PackOptions_t& options) override {
        std::error_code error;
        const fs::path target = fs::weakly_canonical(pack, error);
        if (error) {
            return std::unexpected("bad pack path: " + pack.generic_string());
        }
        Packables_t packables;
        for (const PackSource_t& item : sources) {
            const PackSource_t source{.folder = fs::weakly_canonical(item.folder, error), .mountPoint = item.mountPoint};
            if (error || !fs::is_directory(source.folder, error)) {
                return std::unexpected("not a folder: " + item.folder.generic_string());
            }
            if (!source.mountPoint.empty() && !files::isSafePath(source.mountPoint)) {
                return std::unexpected("bad mount point: " + source.mountPoint);
            }
            const fs::path inside = target.lexically_relative(source.folder);
            if (!inside.empty() && *inside.begin() != "..") {
                return std::unexpected("the pack cannot be written inside the folder it packs: " + pack.generic_string());
            }
            if (auto added = addPackables(packables, source, options); !added) {
                return added;
            }
        }
        if (packables.empty()) {
            return std::unexpected(std::string{"no file to pack"});
        }
        fs::path temp = target;
        temp += ".tmp";
        fs::create_directories(target.parent_path(), error);
        if (auto written = writePack(packables, temp, m_compression.load(), options); !written) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return written;
        }
        fs::rename(temp, target, error);
        if (error) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return std::unexpected("cannot replace " + target.generic_string() + ": " + error.message());
        }
        ZIGZAG_LOG_INFO("files", "built pack {} ({} files)", target.generic_string(), packables.size());
        return {};
    }

    [[nodiscard]] std::expected<std::vector<PackFile_t>, std::string> packContents(const fs::path& pack) const override {
        const auto opened = openChecked(pack);
        if (!opened) {
            return std::unexpected(opened.error());
        }
        std::vector<PackFile_t> contents;
        for (const auto& [path, entry] : (*opened)->entries) {
            PackFile_t file{.path = path, .size = entry.originalSize, .storedSize = entry.storedSize};
            if (entry.codec != kCodecPlain) {
                file.codec = static_cast<ECompression>(entry.codec - 1);
            }
            contents.push_back(std::move(file));
        }
        return contents;
    }

    [[nodiscard]] std::expected<void, std::string> verifyPack(const fs::path& pack) const override {
        const auto opened = openChecked(pack);
        if (!opened) {
            return std::unexpected(opened.error());
        }
        for (const auto& [path, entry] : (*opened)->entries) {
            if (const ReadResult_t bytes = readEntry(**opened, entry, path, m_compression.load()); !bytes) {
                return std::unexpected(bytes.error());
            }
        }
        return {};
    }

    // --- watching ---

    [[nodiscard]] WatchId_t watch(std::string_view relative) override {
        if (!files::isSafePath(relative)) {
            ZIGZAG_LOG_WARN("files", "cannot watch '{}': refused path", relative);
            return 0;
        }
        m_watches.push_back({.id = ++m_lastWatch, .path = std::string{relative}});
        m_checkSoon = true;  // take the starting state at the next pump, not an interval later
        return m_lastWatch;
    }

    void unwatch(WatchId_t watch) override {
        std::erase_if(m_watches, [watch](const Watch_t& item) { return item.id == watch; });
    }

    void pump() override {
        if (m_checking || m_watches.empty() || !watching()) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!m_checkSoon && now - m_lastCheck < std::chrono::duration<double>(interval())) {
            return;
        }
        m_checking = true;
        m_checkSoon = false;
        m_lastCheck = now;
        std::vector<std::pair<WatchId_t, std::string>> targets;
        for (const Watch_t& item : m_watches) {
            targets.emplace_back(item.id, item.path);
        }
        const std::vector<Source_t> current = sources();
        auto results = std::make_shared<CheckResults_t>();
        threading::runThen(
            [targets = std::move(targets), current, results] {
                for (const auto& [id, path] : targets) {
                    results->emplace_back(id, snapshotOf(current, path));
                }
            },
            [this, results] { finishCheck(*results); });
    }

    [[nodiscard]] std::optional<FileChange_t> nextChange(WatchId_t watch) override {
        const auto item = std::ranges::find(m_watches, watch, &Watch_t::id);
        if (item == m_watches.end() || item->changes.empty()) {
            return std::nullopt;
        }
        FileChange_t change = std::move(item->changes.front());
        item->changes.pop_front();
        return change;
    }

private:
    // A pack that is not mounted: its magic bytes, footer and index are checked like mount() does.
    [[nodiscard]] std::expected<std::shared_ptr<const Pack_t>, std::string> openChecked(const fs::path& path) const {
        std::error_code error;
        if (!fs::is_regular_file(path, error)) {
            return std::unexpected(path.generic_string() + ": no such file");
        }
        if (!isPackFile(path)) {
            return std::unexpected(path.generic_string() + ": not a pack file");
        }
        auto pack = openPack(path, m_compression.load() != nullptr);
        if (!pack) {
            return std::unexpected(path.generic_string() + ": " + pack.error());
        }
        return pack;
    }

    // A copy of the mounts: lookups run without holding the lock (a pack's index stays alive through its pointer).
    [[nodiscard]] std::vector<Source_t> sources() const {
        const threading::CSharedLock lock{m_lock};
        return m_sources;
    }

    [[nodiscard]] bool watching() const { return m_vars == nullptr || m_vars->getBool("fs_watch"); }

    [[nodiscard]] double interval() const {
        return m_vars == nullptr ? 0.5 : std::max(0.0, static_cast<double>(m_vars->getFloat("fs_watch_interval")));
    }

    // On the main thread: compares each watch with its last state and queues the differences.
    void finishCheck(CheckResults_t& results) {
        m_checking = false;
        for (auto& [id, snapshot] : results) {
            const auto item = std::ranges::find(m_watches, id, &Watch_t::id);
            if (item == m_watches.end()) {
                continue;  // unwatched while the check ran
            }
            if (item->started) {
                queueChanges(*item, snapshot);
            }
            item->snapshot = std::move(snapshot);
            item->started = true;
        }
    }

    static void queueChanges(Watch_t& item, const Snapshot_t& now) {
        for (const auto& [path, stamp] : now) {
            const auto before = item.snapshot.find(path);
            if (before == item.snapshot.end()) {
                item.changes.push_back({.watch = item.id, .path = path, .change = EFileChange::kAdded});
            } else if (!(before->second == stamp)) {
                item.changes.push_back({.watch = item.id, .path = path, .change = EFileChange::kModified});
            }
        }
        for (const auto& entry : item.snapshot) {
            if (!now.contains(entry.first)) {
                item.changes.push_back({.watch = item.id, .path = entry.first, .change = EFileChange::kRemoved});
            }
        }
    }

    // Mounts and the write root: read from any thread, changed on the main thread.
    ISharedMutex* m_lock = nullptr;
    std::vector<Source_t> m_sources;  // highest priority first
    fs::path m_writeRoot;
    std::atomic<ICompression*> m_compression{nullptr};  // handed in by the host; may change between two reads
    // Watching: main thread only.
    IVars* m_vars = nullptr;
    std::vector<Watch_t> m_watches;
    WatchId_t m_lastWatch = 0;
    std::chrono::steady_clock::time_point m_lastCheck;
    bool m_checkSoon = false;
    bool m_checking = false;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CFiles, IFiles, kFilesInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
