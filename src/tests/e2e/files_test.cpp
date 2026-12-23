#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <fstream>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace zigzag;
namespace fs = std::filesystem;

using Contents_t = std::vector<std::pair<std::string, std::string>>;  // relative path -> text

// files.dll as the test host started it (startFiles: the assets/ folders upward are mounted). Each test mounts its
// own folders under a temporary directory, above the assets mounts, and takes them away again.
class Files : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(fileSystem, nullptr);
        fileSystem->setCompression(nullptr);  // each test hands it in when it needs it
        root =fs::temp_directory_path() / std::format("zigzag_files_{}", testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(root);
        fs::create_directories(root);
    }

    void TearDown() override {
        if (fileSystem == nullptr) {
            return;
        }
        for (const fs::path& folder : mounted) {
            fileSystem->unmount(folder);
        }
        fileSystem->setCompression(nullptr);  // the instance is shared by every test
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    static void writeText(const fs::path& file, const std::string& text) {
        fs::create_directories(file.parent_path());
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
    }

    // A folder under the temporary directory holding these files.
    fs::path makeFolder(const std::string& name, const Contents_t& contents) const {
        const fs::path folder = root / name;
        fs::create_directories(folder);
        for (const auto& [relative, text] : contents) {
            writeText(folder / relative, text);
        }
        return folder;
    }

    bool mount(const fs::path& folder, int priority, const std::string& mountPoint = {}) {
        mounted.push_back(folder);
        return fileSystem->mount(folder, MountOptions_t{.priority = priority, .mountPoint = mountPoint});
    }

    std::string text(std::string_view relative) const {
        const TextResult_t result = fileSystem->readText(relative);
        return result ? *result : "<" + result.error() + ">";
    }

    // Lets the queued jobs finish and runs what they handed to the main thread.
    static void settle() {
        if (IThreads* threads = e2e::threads()) {
            threads->waitAll();
            threads->pumpMain();
        }
    }

    void pumpAndSettle() {
        fileSystem->pump();
        settle();
    }

    static void writeBytes(const fs::path& file, const std::vector<uint8_t>& bytes) {
        fs::create_directories(file.parent_path());
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    static std::vector<uint8_t> bytesOf(const fs::path& file) {
        ReadResult_t bytes = files::readFile(file);
        return bytes ? *bytes : std::vector<uint8_t>{};
    }

    // Bytes that do not compress.
    static std::vector<uint8_t> noise(std::size_t size, uint32_t seed) {
        std::mt19937 random(seed);
        std::vector<uint8_t> bytes(size);
        for (uint8_t& byte : bytes) {
            byte = static_cast<uint8_t>(random());
        }
        return bytes;
    }

    // folder packed into root/<name>, through whatever compression is handed in.
    fs::path pack(const fs::path& folder, const std::string& name, const PackOptions_t& options = {}) {
        const fs::path file = root / name;
        const auto built = fileSystem->buildPack(std::array{PackSource_t{.folder = folder}}, file, options);
        EXPECT_TRUE(built.has_value()) << built.error();
        return file;
    }

    static ICompression* compression() { return e2e::interfaceOf<ICompression>("compression", kCompressionInterface); }

    IFiles* fileSystem = e2e::files();
    fs::path root;
    std::vector<fs::path> mounted;
};

TEST_F(Files, TheHostStartedItAndTheEngineFixturesAreFound) {
    EXPECT_EQ(fileSystem, e2e::interfaceOf<IFiles>("files", kFilesInterface)) << "one instance per process";
    EXPECT_EQ(files::get(), fileSystem) << "bound to this executable";
    EXPECT_FALSE(fileSystem->mounts().empty());

    const auto font = fileSystem->find("fonts/DejaVuSans.ttf");
    ASSERT_TRUE(font.has_value());
    EXPECT_TRUE(fs::is_regular_file(*font));
    EXPECT_TRUE(fileSystem->exists("fonts/DejaVuSans.ttf"));
    EXPECT_EQ(fileSystem->size("fonts/DejaVuSans.ttf"), fs::file_size(*font));
    EXPECT_TRUE(fileSystem->modified("fonts/DejaVuSans.ttf").has_value());
    const ReadResult_t bytes = fileSystem->read("fonts/DejaVuSans.ttf");
    ASSERT_TRUE(bytes.has_value()) << bytes.error();
    EXPECT_EQ(bytes->size(), fs::file_size(*font));

    EXPECT_FALSE(fileSystem->exists("fonts/no_such_file.ttf"));
    EXPECT_FALSE(fileSystem->size("fonts/no_such_file.ttf").has_value());
    EXPECT_FALSE(fileSystem->read("fonts/no_such_file.ttf").has_value());
    EXPECT_FALSE(fileSystem->mount(root / "no_such_folder"));
}

TEST_F(Files, AHigherOrLaterMountShadowsALowerOne) {
    const fs::path low = makeFolder("low", {{"files_test/shared.txt", "low"}, {"files_test/low_only.txt", "low"}});
    const fs::path high = makeFolder("high", {{"files_test/shared.txt", "high"}});
    const fs::path later = makeFolder("later", {{"files_test/shared.txt", "later"}});
    ASSERT_TRUE(mount(high, 200));
    ASSERT_TRUE(mount(low, 100));  // mounted after, but lower
    EXPECT_EQ(text("files_test/shared.txt"), "high");
    EXPECT_EQ(text("files_test/low_only.txt"), "low") << "a file only the lower mount has still shows through";

    ASSERT_TRUE(mount(later, 200));  // same priority, later: wins
    EXPECT_EQ(text("files_test/shared.txt"), "later");
    EXPECT_EQ(fileSystem->mounts().front().folder, fs::weakly_canonical(later));

    ASSERT_TRUE(mount(later, 50));  // mounting again changes the priority
    EXPECT_EQ(text("files_test/shared.txt"), "high");
}

TEST_F(Files, AMountPointPutsAFolderUnderASubPath) {
    const fs::path mod = makeFolder("mod", {{"files_test_map.txt", "castle"}});
    ASSERT_TRUE(mount(mod, 100, "files_test_mods/castle"));
    EXPECT_EQ(text("files_test_mods/castle/files_test_map.txt"), "castle");
    EXPECT_FALSE(fileSystem->exists("files_test_map.txt"));
    EXPECT_EQ(fileSystem->list("files_test_mods/castle"), std::vector<std::string>{"files_test_mods/castle/files_test_map.txt"});
    EXPECT_FALSE(fileSystem->mount(mod, MountOptions_t{.priority = 100, .mountPoint = "../up"}));
}

TEST_F(Files, PathsOutsideTheMountsAreRefused) {
    const fs::path folder = makeFolder("inside", {{"files_test_a.txt", "a"}});
    writeText(root / "files_test_secret.txt", "secret");
    ASSERT_TRUE(mount(folder, 100));
    EXPECT_EQ(text("files_test_a.txt"), "a");

    EXPECT_FALSE(fileSystem->exists("../files_test_secret.txt"));
    const ReadResult_t escaped = fileSystem->read("../files_test_secret.txt");
    ASSERT_FALSE(escaped.has_value());
    EXPECT_TRUE(escaped.error().starts_with("refused path")) << escaped.error();
    EXPECT_FALSE(fileSystem->find("./files_test_a.txt").has_value());
    EXPECT_FALSE(fileSystem->find("x/../files_test_a.txt").has_value());
    EXPECT_FALSE(fileSystem->find((folder / "files_test_a.txt").generic_string()).has_value()) << "absolute";
    EXPECT_FALSE(fileSystem->find((root / "files_test_secret.txt").generic_string()).has_value()) << "absolute";
    EXPECT_TRUE(fileSystem->list("..").empty());
    EXPECT_EQ(fileSystem->watch("../files_test_secret.txt"), 0u);

    ASSERT_TRUE(fileSystem->setWriteRoot(root / "save"));
    const std::vector<uint8_t> bytes{1, 2, 3};
    EXPECT_FALSE(fileSystem->write("../files_test_escape.bin", bytes).has_value());
    EXPECT_FALSE(fileSystem->write((root / "files_test_escape.bin").generic_string(), bytes).has_value());
    EXPECT_FALSE(fs::exists(root / "files_test_escape.bin"));
    EXPECT_FALSE(fileSystem->remove("../files_test_secret.txt"));
    EXPECT_TRUE(fs::exists(root / "files_test_secret.txt"));
}

TEST_F(Files, AWriteIsAtomicAndLandsUnderTheWriteRoot) {
    ASSERT_TRUE(fileSystem->setWriteRoot(root / "save"));
    EXPECT_EQ(fileSystem->writeRoot(), fs::weakly_canonical(root / "save"));
    const fs::path target = root / "save" / "slot" / "1.sav";

    ASSERT_TRUE(fileSystem->write("slot/1.sav", std::vector<uint8_t>{1, 2, 3}).has_value());
    EXPECT_EQ(fs::file_size(target), 3u);
    ASSERT_TRUE(fileSystem->write("slot/1.sav", std::vector<uint8_t>{9}).has_value()) << "replaces the old file";
    EXPECT_EQ(fs::file_size(target), 1u);
    EXPECT_FALSE(fs::exists(root / "save" / "slot" / "1.sav.tmp")) << "the temporary file was renamed";
    EXPECT_EQ(std::distance(fs::directory_iterator(root / "save" / "slot"), fs::directory_iterator()), 1);

    EXPECT_FALSE(fileSystem->exists("slot/1.sav")) << "the write root is not mounted for reading by itself";
    ASSERT_TRUE(mount(root / "save", 100));
    const ReadResult_t back = fileSystem->read("slot/1.sav");
    ASSERT_TRUE(back.has_value()) << back.error();
    EXPECT_EQ(*back, std::vector<uint8_t>{9});

    EXPECT_TRUE(fileSystem->remove("slot/1.sav"));
    EXPECT_FALSE(fs::exists(target));
    EXPECT_FALSE(fileSystem->remove("slot/1.sav"));
}

TEST_F(Files, ListingMergesTheMounts) {
    const fs::path low = makeFolder("low", {{"files_test_list/a.hlsl", "low"},
                                            {"files_test_list/b.hlsl", "low"},
                                            {"files_test_list/readme.txt", "low"},
                                            {"files_test_list/sub/c.hlsl", "low"}});
    const fs::path high = makeFolder("high", {{"files_test_list/b.hlsl", "high"}, {"files_test_list/d.hlsl", "high"}});
    ASSERT_TRUE(mount(low, 100));
    ASSERT_TRUE(mount(high, 200));

    const std::vector<std::string> shaders{"files_test_list/a.hlsl", "files_test_list/b.hlsl", "files_test_list/d.hlsl"};
    EXPECT_EQ(fileSystem->list("files_test_list", "*.hlsl"), shaders) << "sorted, each name once, sub folders not entered";
    EXPECT_EQ(fileSystem->list("files_test_list").size(), 4u);
    EXPECT_EQ(fileSystem->list("files_test_list", "readme.*"), std::vector<std::string>{"files_test_list/readme.txt"});
    EXPECT_EQ(text("files_test_list/b.hlsl"), "high");
    EXPECT_TRUE(fileSystem->list("files_test_no_such_folder").empty());
}

TEST_F(Files, ReadAsyncDeliversOnTheMainThread) {
    ASSERT_NE(e2e::threads(), nullptr);
    ASSERT_TRUE(mount(makeFolder("async", {{"files_test_async.txt", "hello"}}), 100));

    struct Result_t {
        int calls = 0;
        bool onMain = false;
        bool ok = false;
        std::string text;
    };
    const ReadDoneFn done = [](ReadResult_t& result, void* user) {
        auto* out = static_cast<Result_t*>(user);
        ++out->calls;
        out->onMain = e2e::threads()->isMainThread();
        out->ok = result.has_value();
        if (result) {
            out->text.assign(result->begin(), result->end());
        }
    };
    Result_t found;
    Result_t missing;
    fileSystem->readAsync("files_test_async.txt", done, &found);
    fileSystem->readAsync("files_test_no_such_file.txt", done, &missing);
    e2e::threads()->waitAll();
    EXPECT_EQ(found.calls, 0) << "nothing runs on the main thread behind its back";
    e2e::threads()->pumpMain();
    EXPECT_EQ(found.calls, 1);
    EXPECT_TRUE(found.onMain);
    EXPECT_TRUE(found.ok);
    EXPECT_EQ(found.text, "hello");
    EXPECT_EQ(missing.calls, 1);
    EXPECT_FALSE(missing.ok);
}

TEST_F(Files, AChangedFileIsReportedOnce) {
    auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IVars* vars = factory->createVars();
    fileSystem->bindVars(vars);
    ASSERT_TRUE(vars->set("fs_watch_interval", 0.0f).has_value());  // check at every pump
    vars->commit();

    const fs::path folder = makeFolder("watched", {{"files_test_watch/a.txt", "one"}});
    ASSERT_TRUE(mount(folder, 100));
    const WatchId_t watch = fileSystem->watch("files_test_watch");
    ASSERT_NE(watch, 0u);
    pumpAndSettle();  // the starting state
    EXPECT_FALSE(fileSystem->nextChange(watch).has_value());

    const fs::path file = folder / "files_test_watch" / "a.txt";
    writeText(file, "changed");
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));  // whatever the clock resolution
    pumpAndSettle();
    const auto change = fileSystem->nextChange(watch);
    ASSERT_TRUE(change.has_value());
    EXPECT_EQ(change->watch, watch);
    EXPECT_EQ(change->path, "files_test_watch/a.txt");
    EXPECT_EQ(change->change, EFileChange::kModified);
    EXPECT_FALSE(fileSystem->nextChange(watch).has_value());
    pumpAndSettle();
    EXPECT_FALSE(fileSystem->nextChange(watch).has_value()) << "reported once";

    writeText(folder / "files_test_watch" / "b.txt", "new");
    pumpAndSettle();
    const auto added = fileSystem->nextChange(watch);
    ASSERT_TRUE(added.has_value());
    EXPECT_EQ(added->path, "files_test_watch/b.txt");
    EXPECT_EQ(added->change, EFileChange::kAdded);

    fs::remove(file);
    pumpAndSettle();
    const auto removed = fileSystem->nextChange(watch);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(removed->path, "files_test_watch/a.txt");
    EXPECT_EQ(removed->change, EFileChange::kRemoved);

    fileSystem->unwatch(watch);
    writeText(folder / "files_test_watch" / "b.txt", "changed again");
    pumpAndSettle();
    EXPECT_FALSE(fileSystem->nextChange(watch).has_value()) << "unwatched";

    fileSystem->bindVars(nullptr);  // the instance is shared by every test
}

TEST_F(Files, TwoWatchesOnOneFolderEachGetTheChangeOnce) {
    auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IVars* vars = factory->createVars();
    fileSystem->bindVars(vars);
    ASSERT_TRUE(vars->set("fs_watch_interval", 0.0f).has_value());
    vars->commit();

    const fs::path folder = makeFolder("shared_watch", {{"files_test_two/a.txt", "one"}});
    ASSERT_TRUE(mount(folder, 100));
    const WatchId_t shaders = fileSystem->watch("files_test_two");
    const WatchId_t materials = fileSystem->watch("files_test_two");
    ASSERT_NE(shaders, materials);
    pumpAndSettle();  // the starting state

    const fs::path file = folder / "files_test_two" / "a.txt";
    writeText(file, "changed");
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));
    pumpAndSettle();

    const auto first = fileSystem->nextChange(shaders);
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->watch, shaders);
    EXPECT_EQ(first->path, "files_test_two/a.txt");
    EXPECT_FALSE(fileSystem->nextChange(shaders).has_value()) << "once";
    pumpAndSettle();  // the other owner takes its change later: it stays queued
    const auto second = fileSystem->nextChange(materials);
    ASSERT_TRUE(second.has_value()) << "taking one watch's change leaves the other's";
    EXPECT_EQ(second->watch, materials);
    EXPECT_EQ(second->path, "files_test_two/a.txt");
    EXPECT_EQ(second->change, EFileChange::kModified);
    EXPECT_FALSE(fileSystem->nextChange(materials).has_value()) << "once";
    EXPECT_FALSE(fileSystem->nextChange(0).has_value()) << "an unknown watch has nothing";

    fileSystem->unwatch(shaders);
    fileSystem->unwatch(materials);
    fileSystem->bindVars(nullptr);
}

TEST_F(Files, UnmountRemovesItsFiles) {
    const fs::path folder = makeFolder("gone", {{"files_test_gone.txt", "here"}});
    ASSERT_TRUE(mount(folder, 100));
    EXPECT_TRUE(fileSystem->exists("files_test_gone.txt"));
    EXPECT_TRUE(fileSystem->unmount(folder));
    EXPECT_FALSE(fileSystem->exists("files_test_gone.txt"));
    EXPECT_FALSE(fileSystem->unmount(folder)) << "already gone";
}

// --- packs ---

// The pack format of docs/files.md, written by hand, so the tests can make indexes buildPack never writes.
uint64_t fnv1a(std::string_view bytes) {
    uint64_t hash = 14695981039346656037ull;
    for (const char byte : bytes) {
        hash ^= static_cast<uint8_t>(byte);
        hash *= 1099511628211ull;
    }
    return hash;
}

void putNumber(std::vector<uint8_t>& out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}

uint64_t numberAt(const std::vector<uint8_t>& bytes, std::size_t at) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(bytes[at + i]) << (8 * i);
    }
    return value;
}

struct Record_t {  // one plain (uncompressed) index entry
    std::string path;
    uint64_t offset = 0;
    uint64_t size = 0;
    uint64_t checksum = 0;
};

Record_t plainRecord(const std::string& path, uint64_t offset, std::string_view text) {
    return {.path = path, .offset = offset, .size = text.size(), .checksum = fnv1a(text)};
}

// Header, data, an index of records, footer.
std::vector<uint8_t> handPack(const std::string& data, const std::vector<Record_t>& records) {
    std::vector<uint8_t> out{'Z', 'Z', 'P', 'K'};
    putNumber(out, 1, 4);
    out.insert(out.end(), data.begin(), data.end());
    const uint64_t indexOffset = out.size();
    std::vector<uint8_t> index;
    putNumber(index, records.size(), 4);
    for (const Record_t& record : records) {
        putNumber(index, record.path.size(), 2);
        index.insert(index.end(), record.path.begin(), record.path.end());
        putNumber(index, record.offset, 8);
        putNumber(index, record.size, 8);  // stored
        putNumber(index, record.size, 8);  // original
        putNumber(index, 0, 1);            // plain
        putNumber(index, record.checksum, 8);
    }
    out.insert(out.end(), index.begin(), index.end());
    out.insert(out.end(), {'Z', 'Z', 'P', 'K'});
    putNumber(out, 1, 4);
    putNumber(out, indexOffset, 8);
    putNumber(out, index.size(), 8);
    putNumber(out, fnv1a(std::string_view{reinterpret_cast<const char*>(index.data()), index.size()}), 8);
    return out;
}

TEST_F(Files, APackReadsTheSameBytesAsItsFolder) {
    ICompression* codecs = compression();
    ASSERT_NE(codecs, nullptr);
    std::string repeated;
    for (int i = 0; i < 2000; ++i) {
        repeated += std::format("line {} of a text that compresses well\n", i % 7);
    }
    const fs::path folder = makeFolder("source", {{"files_test_pack/text.txt", repeated},
                                                  {"files_test_pack/sub/deep/small.txt", "x"},
                                                  {"files_test_pack/empty.txt", ""}});
    writeBytes(folder / "files_test_pack" / "noise.bin", noise(4096, 1));

    const fs::path plain = pack(folder, "plain.zzpk");  // no compression handed in: every entry plain
    fileSystem->setCompression(codecs);
    const fs::path packed = pack(folder, "packed.zzpk");
    const fs::path stored = pack(folder, "stored.zzpk", PackOptions_t{.codec = std::nullopt});
    EXPECT_LT(fs::file_size(packed), fs::file_size(plain));
    EXPECT_EQ(fs::file_size(stored), fs::file_size(plain));

    for (const fs::path& file : {plain, packed}) {
        ASSERT_TRUE(mount(file, 100)) << file;
        EXPECT_TRUE(fileSystem->mounts().front().pack);
        int count = 0;
        for (const auto& entry : fs::recursive_directory_iterator(folder)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            const std::string relative = entry.path().lexically_relative(folder).generic_string();
            const ReadResult_t bytes = fileSystem->read(relative);
            ASSERT_TRUE(bytes.has_value()) << bytes.error();
            EXPECT_EQ(*bytes, bytesOf(entry.path())) << relative;
            EXPECT_TRUE(fileSystem->exists(relative));
            EXPECT_TRUE(files::exists(relative)) << "the helper sees pack entries too";
            EXPECT_FALSE(fileSystem->find(relative).has_value()) << "a pack entry has no real path";
            EXPECT_EQ(fileSystem->size(relative), entry.file_size());
            EXPECT_TRUE(fileSystem->modified(relative).has_value());
            ++count;
        }
        EXPECT_EQ(count, 4);
        EXPECT_EQ(text("files_test_pack/sub/deep/small.txt"), "x");
        EXPECT_FALSE(fileSystem->exists("files_test_pack/no_such_file.txt"));
        EXPECT_FALSE(fileSystem->read("files_test_pack/../files_test_pack/text.txt").has_value());
        EXPECT_TRUE(fileSystem->unmount(file));
        EXPECT_FALSE(fileSystem->exists("files_test_pack/text.txt"));
    }
}

TEST_F(Files, APackAndAFolderShadowEachOtherBothWays) {
    const fs::path folder = makeFolder("folder", {{"files_test_shadow/shared.txt", "folder"}, {"files_test_shadow/folder_only.txt", "folder"}});
    const fs::path source = makeFolder("pack_source", {{"files_test_shadow/shared.txt", "pack"}, {"files_test_shadow/pack_only.txt", "pack"}});
    const fs::path file = pack(source, "shadow.zzpk");

    ASSERT_TRUE(mount(file, 200));
    ASSERT_TRUE(mount(folder, 100));
    EXPECT_EQ(text("files_test_shadow/shared.txt"), "pack");
    EXPECT_EQ(text("files_test_shadow/folder_only.txt"), "folder") << "the lower folder still shows through";
    EXPECT_EQ(text("files_test_shadow/pack_only.txt"), "pack");
    EXPECT_FALSE(fileSystem->find("files_test_shadow/shared.txt").has_value()) << "the winner is a pack entry";
    EXPECT_TRUE(fileSystem->find("files_test_shadow/folder_only.txt").has_value());

    ASSERT_TRUE(mount(folder, 300));  // the folder above the pack
    EXPECT_EQ(text("files_test_shadow/shared.txt"), "folder");
    EXPECT_TRUE(fileSystem->find("files_test_shadow/shared.txt").has_value());
    EXPECT_EQ(text("files_test_shadow/pack_only.txt"), "pack") << "the lower pack still shows through";

    ASSERT_TRUE(mount(file, 300));  // same priority, later: wins
    EXPECT_EQ(text("files_test_shadow/shared.txt"), "pack");

    EXPECT_TRUE(fileSystem->unmount(file));
    EXPECT_EQ(text("files_test_shadow/shared.txt"), "folder");
    EXPECT_FALSE(fileSystem->exists("files_test_shadow/pack_only.txt"));
}

TEST_F(Files, APackMountsUnderAMountPoint) {
    const fs::path source = makeFolder("mod", {{"files_test_map.txt", "castle"}, {"maps/files_test_keep.txt", "keep"}});
    ASSERT_TRUE(mount(pack(source, "mod.zzpk"), 100, "files_test_pack_mods/castle"));
    EXPECT_EQ(text("files_test_pack_mods/castle/files_test_map.txt"), "castle");
    EXPECT_EQ(text("files_test_pack_mods/castle/maps/files_test_keep.txt"), "keep");
    EXPECT_FALSE(fileSystem->exists("files_test_map.txt"));
    EXPECT_EQ(fileSystem->list("files_test_pack_mods/castle"), std::vector<std::string>{"files_test_pack_mods/castle/files_test_map.txt"});
    EXPECT_EQ(fileSystem->list("files_test_pack_mods/castle/maps"),
              std::vector<std::string>{"files_test_pack_mods/castle/maps/files_test_keep.txt"});
}

TEST_F(Files, ListingMergesPacksAndFolders) {
    const fs::path low = makeFolder("low", {{"files_test_plist/a.hlsl", "low"},
                                            {"files_test_plist/b.hlsl", "low"},
                                            {"files_test_plist/readme.txt", "low"},
                                            {"files_test_plist/sub/c.hlsl", "low"}});
    const fs::path high = makeFolder("high", {{"files_test_plist/b.hlsl", "high"}, {"files_test_plist/d.hlsl", "high"}});
    ASSERT_TRUE(mount(pack(low, "low.zzpk"), 100));
    ASSERT_TRUE(mount(high, 200));

    const std::vector<std::string> shaders{"files_test_plist/a.hlsl", "files_test_plist/b.hlsl", "files_test_plist/d.hlsl"};
    EXPECT_EQ(fileSystem->list("files_test_plist", "*.hlsl"), shaders) << "sorted, each name once, sub folders not entered";
    EXPECT_EQ(fileSystem->list("files_test_plist").size(), 4u);
    EXPECT_EQ(fileSystem->list("files_test_plist/sub"), std::vector<std::string>{"files_test_plist/sub/c.hlsl"});
    EXPECT_EQ(text("files_test_plist/b.hlsl"), "high");
}

TEST_F(Files, ReadAsyncReadsFromAPack) {
    ASSERT_NE(e2e::threads(), nullptr);
    ASSERT_NE(compression(), nullptr);
    fileSystem->setCompression(compression());
    const std::string hello(5000, 'h');
    ASSERT_TRUE(mount(pack(makeFolder("async", {{"files_test_async_pack.txt", hello}}), "async.zzpk"), 100));

    struct Result_t {
        bool onMain = false;
        std::string text;
    };
    Result_t result;
    fileSystem->readAsync(
        "files_test_async_pack.txt",
        [](ReadResult_t& read, void* user) {
            auto* out = static_cast<Result_t*>(user);
            out->onMain = e2e::threads()->isMainThread();
            out->text = read ? std::string(read->begin(), read->end()) : "<" + read.error() + ">";
        },
        &result);
    settle();
    EXPECT_TRUE(result.onMain);
    EXPECT_EQ(result.text, hello);
}

TEST_F(Files, BrokenPacksFailCleanly) {
    const fs::path source = makeFolder("broken_source", {{"files_test_broken/a.txt", std::string(1000, 'a')}, {"files_test_broken/b.txt", "bbb"}});
    const std::vector<uint8_t> good = bytesOf(pack(source, "good.zzpk"));  // plain entries; a.txt is the first, at 8
    ASSERT_GT(good.size(), 1040u);
    const auto variant = [&](const std::string& name, const std::vector<uint8_t>& bytes) {
        writeBytes(root / name, bytes);
        return root / name;
    };

    EXPECT_FALSE(mount(variant("cut.zzpk", {good.begin(), good.end() - 10}), 100)) << "truncated";
    EXPECT_FALSE(mount(variant("head.zzpk", {good.begin(), good.begin() + 20}), 100)) << "only the start";
    EXPECT_FALSE(mount(variant("empty.zzpk", {}), 100));
    writeText(root / "text.zzpk", "hello, I am not a pack at all, only some text");
    EXPECT_FALSE(mount(root / "text.zzpk", 100)) << "no magic";

    std::vector<uint8_t> index = good;
    index[numberAt(good, good.size() - 24) + 6] ^= 0xFF;  // a byte of the first path in the index
    EXPECT_FALSE(mount(variant("index.zzpk", index), 100)) << "corrupt index";
    std::vector<uint8_t> footer = good;
    footer[good.size() - 12] ^= 0x01;  // the index size
    EXPECT_FALSE(mount(variant("footer.zzpk", footer), 100)) << "corrupt footer";
    EXPECT_FALSE(fileSystem->exists("files_test_broken/b.txt")) << "nothing of a refused pack is mounted";

    std::vector<uint8_t> entry = good;
    entry[8 + 500] ^= 0xFF;
    ASSERT_TRUE(mount(variant("entry.zzpk", entry), 100)) << "the index is fine";
    const ReadResult_t corrupt = fileSystem->read("files_test_broken/a.txt");
    ASSERT_FALSE(corrupt.has_value());
    EXPECT_NE(corrupt.error().find("checksum"), std::string::npos) << corrupt.error();
    EXPECT_EQ(text("files_test_broken/b.txt"), "bbb") << "the other entries still read";

    ASSERT_NE(compression(), nullptr);
    fileSystem->setCompression(compression());
    std::vector<uint8_t> packed = bytesOf(pack(source, "packed.zzpk"));
    packed[8 + 6] ^= 0xFF;  // inside the first entry (a.txt, compressed to a few bytes)
    ASSERT_TRUE(mount(variant("packed_entry.zzpk", packed), 200));
    EXPECT_FALSE(fileSystem->read("files_test_broken/a.txt").has_value()) << "a corrupt compressed entry";
}

TEST_F(Files, ACompressedPackIsRefusedWithoutCompression) {
    ASSERT_NE(compression(), nullptr);
    const fs::path source = makeFolder("needs", {{"files_test_needs.txt", std::string(4000, 'n')}});
    fileSystem->setCompression(compression());
    const fs::path file = pack(source, "needs.zzpk");
    fileSystem->setCompression(nullptr);
    EXPECT_FALSE(mount(file, 100)) << "compressed entries and no compression handed in";
    EXPECT_FALSE(fileSystem->exists("files_test_needs.txt"));

    fileSystem->setCompression(compression());
    ASSERT_TRUE(mount(file, 100));
    EXPECT_EQ(text("files_test_needs.txt"), std::string(4000, 'n'));
    fileSystem->setCompression(nullptr);  // taken away after the mount: reading fails cleanly
    const ReadResult_t bytes = fileSystem->read("files_test_needs.txt");
    ASSERT_FALSE(bytes.has_value());
    EXPECT_NE(bytes.error().find("setCompression"), std::string::npos) << bytes.error();

    const fs::path plain = pack(source, "plain.zzpk");  // built without compression: plain, mounts without it
    ASSERT_TRUE(mount(plain, 200));
    EXPECT_EQ(text("files_test_needs.txt"), std::string(4000, 'n'));
}

TEST_F(Files, AnIndexWithUnsafeDuplicateOrOutOfRangeEntriesIsRefused) {
    const auto handMount = [&](const std::string& name, const std::string& data, const std::vector<Record_t>& records) {
        writeBytes(root / name, handPack(data, records));
        return mount(root / name, 100);
    };
    ASSERT_TRUE(handMount("ok.zzpk", "hello", {plainRecord("files_test_hand/ok.txt", 8, "hello")})) << "the hand-written format is right";
    EXPECT_EQ(text("files_test_hand/ok.txt"), "hello");

    for (const std::string& path : {"../files_test_escape.txt", "/files_test_abs.txt", "files_test_hand\\win.txt", "files_test_hand//x.txt",
                                    "C:/files_test.txt", "files_test_hand/./x.txt", ""}) {
        EXPECT_FALSE(handMount("unsafe.zzpk", "hello", {plainRecord(path, 8, "hello")})) << "unsafe: '" << path << "'";
    }
    EXPECT_FALSE(handMount("duplicate.zzpk", "hello",
                           {plainRecord("files_test_hand/dup.txt", 8, "hello"), plainRecord("files_test_hand/dup.txt", 8, "hello")}))
        << "duplicate";
    EXPECT_FALSE(handMount("past.zzpk", "hello", {{.path = "files_test_hand/past.txt", .offset = 8, .size = 100, .checksum = 0}}))
        << "past the end";
    EXPECT_FALSE(handMount("header.zzpk", "hello", {plainRecord("files_test_hand/header.txt", 2, "hello")})) << "inside the header";
    EXPECT_FALSE(fileSystem->exists("files_test_hand/dup.txt"));
}

TEST_F(Files, ALargeEntryRoundTrips) {
    ASSERT_NE(compression(), nullptr);
    std::vector<uint8_t> large = noise(3 * 1024 * 1024, 7);
    for (std::size_t i = 0; i < 4 * 1024 * 1024; ++i) {
        large.push_back(static_cast<uint8_t>(i % 251));
    }
    const fs::path source = root / "large";
    writeBytes(source / "files_test_large.bin", large);

    const fs::path plain = pack(source, "large_plain.zzpk");
    fileSystem->setCompression(compression());
    const fs::path packed = pack(source, "large_packed.zzpk");
    EXPECT_LT(fs::file_size(packed), fs::file_size(plain));
    for (const fs::path& file : {plain, packed}) {
        ASSERT_TRUE(mount(file, 100));
        const ReadResult_t bytes = fileSystem->read("files_test_large.bin");
        ASSERT_TRUE(bytes.has_value()) << bytes.error();
        EXPECT_TRUE(*bytes == large) << file;
        EXPECT_EQ(fileSystem->size("files_test_large.bin"), large.size());
        EXPECT_TRUE(fileSystem->unmount(file));
    }
}

TEST_F(Files, AWatchOnAPackEntryNeverFires) {
    auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IVars* vars = factory->createVars();
    fileSystem->bindVars(vars);
    ASSERT_TRUE(vars->set("fs_watch_interval", 0.0f).has_value());
    vars->commit();

    const fs::path file = pack(makeFolder("watched", {{"files_test_watch_pack/a.txt", "one"}}), "watched.zzpk");
    ASSERT_TRUE(mount(file, 100));
    const WatchId_t entry = fileSystem->watch("files_test_watch_pack/a.txt");
    const WatchId_t folder = fileSystem->watch("files_test_watch_pack");
    pumpAndSettle();  // the starting state
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));
    pumpAndSettle();
    EXPECT_FALSE(fileSystem->nextChange(entry).has_value()) << "pack contents do not change at run time";
    EXPECT_FALSE(fileSystem->nextChange(folder).has_value());

    fileSystem->unwatch(entry);
    fileSystem->unwatch(folder);
    fileSystem->bindVars(nullptr);
}

TEST_F(Files, BuildPackRefusesBadInput) {
    const auto build = [&](const PackSource_t& source, const fs::path& pack, const PackOptions_t& options = {}) {
        return fileSystem->buildPack(std::array{source}, pack, options).has_value();
    };
    EXPECT_FALSE(build({.folder = root / "no_such_folder"}, root / "x.zzpk"));
    const fs::path folder = makeFolder("inside", {{"a.txt", "a"}});
    EXPECT_FALSE(build({.folder = folder}, folder / "self.zzpk")) << "a pack inside the folder it packs";
    EXPECT_FALSE(fs::exists(folder / "self.zzpk"));
    EXPECT_FALSE(build({.folder = folder, .mountPoint = "../up"}, root / "x.zzpk"));
    EXPECT_FALSE(build({.folder = folder}, root / "x.zzpk", {.include = {"*.png"}})) << "nothing left to pack";
    EXPECT_FALSE(fileSystem->buildPack({}, root / "x.zzpk").has_value()) << "no source";
    EXPECT_FALSE(fs::exists(root / "x.zzpk"));
}

TEST_F(Files, BuildPackMergesFoldersAndFiltersByPattern) {
    const fs::path base = makeFolder("base", {{"a.txt", "base"}, {"sub/b.txt", "base"}, {"sub/b.psd", "raw"}, {"raw/deep/c.txt", "raw"}});
    const fs::path over = makeFolder("over", {{"a.txt", "over"}, {"new.txt", "over"}});
    const fs::path mod = makeFolder("mod", {{"map.txt", "mod"}});
    const fs::path file = root / "merged.zzpk";
    const auto built = fileSystem->buildPack(std::array{PackSource_t{.folder = base}, PackSource_t{.folder = over},
                                                        PackSource_t{.folder = mod, .mountPoint = "mods/castle"}},
                                             file, {.exclude = {"*.psd", "raw/*"}});
    ASSERT_TRUE(built.has_value()) << built.error();
    const auto contents = fileSystem->packContents(file);
    ASSERT_TRUE(contents.has_value()) << contents.error();
    std::vector<std::string> paths;
    for (const PackFile_t& item : *contents) {
        paths.push_back(item.path);
    }
    EXPECT_EQ(paths, (std::vector<std::string>{"a.txt", "mods/castle/map.txt", "new.txt", "sub/b.txt"}));
    ASSERT_TRUE(mount(file, 100));
    EXPECT_EQ(text("a.txt"), "over") << "the later folder wins";
    EXPECT_EQ(text("mods/castle/map.txt"), "mod");

    ASSERT_TRUE(fileSystem->buildPack(std::array{PackSource_t{.folder = base}}, root / "only.zzpk", {.include = {"sub/*"}, .exclude = {"*.psd"}}));
    ASSERT_TRUE(fileSystem->packContents(root / "only.zzpk").has_value());
    EXPECT_EQ(fileSystem->packContents(root / "only.zzpk")->size(), 1u) << "exclude wins over include";
}

}  // namespace
