#include "engine/host/drawing.hpp"
#include "engine/host/game_files.hpp"
#include "engine/interface/i_assets.hpp"
#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_shaders.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace zigzag;
namespace fs = std::filesystem;

using Contents_t = std::vector<std::pair<std::string, std::string>>;  // relative path -> text

// Shipping a game: tools/pack run as a program, and the host helper that mounts what it made. Each test starts with
// nothing mounted, so a file is found only where the test put it.
class Pack : public testing::Test {
protected:
    void SetUp() override {
        before = fileSystem->mounts();
        unmountAll();
        root = fs::temp_directory_path() / std::format("zigzag_pack_{}", testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(root);
        fs::create_directories(root);
    }

    void TearDown() override {
        unmountAll();
        for (const Mount_t& mount : before) {
            EXPECT_TRUE(fileSystem->mount(mount.folder, {.priority = mount.priority, .mountPoint = mount.mountPoint}));
        }
        fileSystem->setCompression(nullptr);  // the instance is shared by every test
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    void unmountAll() const {
        for (const Mount_t& mount : fileSystem->mounts()) {
            fileSystem->unmount(mount.folder);
        }
    }

    static void writeText(const fs::path& file, const std::string& text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
    }

    std::string makeFolder(const std::string& name, const Contents_t& contents) const {
        for (const auto& [relative, text] : contents) {
            writeText(root / name / relative, text);
        }
        return quoted(root / name);
    }

    static std::string quoted(const fs::path& path) { return "\"" + path.string() + "\""; }

    // Runs the tool. true: exit code 0. Its output lands in `output`.
    bool tool(const std::string& arguments) {
        const fs::path log = root / "tool.txt";
        std::string command = quoted(executableDir() / "../tools/zigzag_pack") + " " + arguments + " > " + quoted(log) + " 2>&1";
#ifdef _WIN32
        command = "\"" + command + "\"";  // cmd removes the first and the last quote of the line
#endif
        const int code = std::system(command.c_str());
        output = files::readTextFile(log).value_or("");
        return code == 0;
    }

    std::string text(std::string_view relative) const { return fileSystem->readText(relative).value_or("<missing>"); }

    IFiles* fileSystem = e2e::files();
    std::vector<Mount_t> before;
    fs::path root;
    std::string output;
};

TEST_F(Pack, TheToolBuildsListsAndVerifies) {
    const std::string assets = makeFolder("assets", {{"shaders/sky.hlsl", std::string(5000, 's')},
                                                     {"maps/town.map", "town"},
                                                     {"maps/town.psd", "raw"},
                                                     {"any thing/no_extension", "x"}});
    const std::string extra = makeFolder("extra", {{"readme.txt", "castle"}});
    const std::string file = quoted(root / "out" / "game.pack");
    ASSERT_TRUE(tool("build " + file + " " + assets + " --at mods/castle " + extra + " --exclude " + quoted("*.psd"))) << output;
    ASSERT_TRUE(tool("verify " + file)) << output;
    ASSERT_TRUE(tool("list " + file)) << output;
    EXPECT_TRUE(output.contains("shaders/sky.hlsl")) << output;
    EXPECT_TRUE(output.contains("zstd")) << output;
    EXPECT_FALSE(output.contains("town.psd")) << output;

    fileSystem->setCompression(e2e::interfaceOf<ICompression>("compression", kCompressionInterface));
    ASSERT_TRUE(fileSystem->mount(root / "out" / "game.pack"));
    EXPECT_EQ(text("shaders/sky.hlsl"), std::string(5000, 's'));
    EXPECT_EQ(text("maps/town.map"), "town");
    EXPECT_EQ(text("any thing/no_extension"), "x");
    EXPECT_EQ(text("mods/castle/readme.txt"), "castle");
}

TEST_F(Pack, TheSameInputGivesTheSameBytes) {
    const Contents_t contents{{"b.txt", std::string(3000, 'b')}, {"a/z.txt", "z"}, {"a.txt", "a"}, {"c/d/e.bin", std::string(9000, 'e')}};
    const std::string one = makeFolder("one", contents);
    const std::string two = makeFolder("two", {contents.rbegin(), contents.rend()});  // created in another order
    fs::last_write_time(root / "two" / "a.txt", fs::last_write_time(root / "two" / "a.txt") - std::chrono::hours(5));
    ASSERT_TRUE(tool("build " + quoted(root / "one.pack") + " " + one)) << output;
    ASSERT_TRUE(tool("build " + quoted(root / "two.pack") + " " + two)) << output;
    const ReadResult_t first = files::readFile(root / "one.pack");
    const ReadResult_t second = files::readFile(root / "two.pack");
    ASSERT_TRUE(first && second);
    EXPECT_TRUE(*first == *second);
}

TEST_F(Pack, TheToolFailsWithAnErrorAndANonZeroExitCode) {
    const std::string assets = makeFolder("assets", {{"a.txt", std::string(1000, 'a')}});
    const std::string file = quoted(root / "a.pack");
    EXPECT_FALSE(tool("")) << "no command";
    EXPECT_TRUE(output.contains("usage")) << output;
    EXPECT_FALSE(tool("build " + file)) << "no folder";
    EXPECT_FALSE(tool("build " + file + " " + quoted(root / "missing")));
    EXPECT_TRUE(output.contains("not a folder")) << output;
    EXPECT_FALSE(tool("build " + file + " " + assets + " --include " + quoted("*.png")));
    EXPECT_TRUE(output.contains("no file to pack")) << output;
    EXPECT_FALSE(tool("build " + file + " " + assets + " --codec rar"));
    EXPECT_FALSE(tool("build " + file + " " + assets + " --level 9999"));
    EXPECT_FALSE(tool("verify " + file)) << "never written";
    EXPECT_FALSE(tool("list " + file + " --engine " + quoted(root)));
    EXPECT_TRUE(output.contains("no engine modules")) << output;
}

TEST_F(Pack, ADamagedPackIsRefused) {
    const std::string assets = makeFolder("assets", {{"a.txt", std::string(1000, 'a')}, {"b.txt", "b"}});
    ASSERT_TRUE(tool("build " + quoted(root / "good.pack") + " " + assets + " --codec none")) << output;
    const std::string good = files::readTextFile(root / "good.pack").value();

    std::string entry = good;
    entry[8 + 500] ^= 0x01;  // inside a.txt
    writeText(root / "entry.pack", entry);
    EXPECT_FALSE(tool("verify " + quoted(root / "entry.pack")));
    EXPECT_TRUE(output.contains("a.txt: checksum")) << output;

    writeText(root / "game" / "engine.pack", good);
    writeText(root / "game" / "cut.pack", good.substr(0, good.size() - 5));
    writeText(root / "game" / "text.pack", "not a pack at all");
    EXPECT_FALSE(tool("verify " + quoted(root / "game" / "cut.pack")));
    EXPECT_FALSE(tool("list " + quoted(root / "game" / "text.pack")));
    const GameFiles_t game = mountGameFiles(e2e::host(), {.dir = root / "game"});
    EXPECT_EQ(game.mounted, std::vector<fs::path>{root / "game" / "engine.pack"});
    EXPECT_EQ(game.refused.size(), 2u);
    EXPECT_EQ(text("b.txt"), "b") << "the good pack still works";
}

TEST_F(Pack, LaterPacksAndLooseFoldersOverrideEarlierOnes) {
    // Lowest first. File j is in the packs 0..j, so pack j must win it; shared.txt is in all of them.
    const std::vector<std::string> packs{"engine.pack", "aaa.pack", "game.pack", "patches/1.pack", "patches/2.pack", "mods/castle.pack"};
    const fs::path game = root / "game";
    for (std::size_t i = 0; i < packs.size(); ++i) {
        Contents_t contents{{"shared.txt", packs[i]}};
        for (std::size_t j = i; j < packs.size(); ++j) {
            contents.emplace_back(std::format("{}.txt", j), packs[i]);
        }
        ASSERT_TRUE(tool("build " + quoted(game / packs[i]) + " " + makeFolder(std::format("source{}", i), contents))) << output;
    }
    const GameFiles_t shipped = mountGameFiles(e2e::host(), {.dir = game});
    EXPECT_EQ(shipped.mounted.size(), packs.size());
    EXPECT_TRUE(shipped.refused.empty());
    for (std::size_t i = 0; i < packs.size(); ++i) {
        EXPECT_EQ(text(std::format("{}.txt", i)), packs[i]);
    }
    EXPECT_EQ(text("shared.txt"), packs.back());

    makeFolder("loose", {{"shared.txt", "loose"}});
    makeFolder("listed", {{"shared.txt", "listed"}});
    unmountAll();
    EXPECT_TRUE(mountGameFiles(e2e::host(), {.dir = game, .looseFolders = {root / "loose"}}).refused.empty());
    EXPECT_EQ(text("shared.txt"), "loose");
    unmountAll();
    writeText(game / "assets.mounts", (root / "listed").string() + "\n" + (root / "missing").string() + "\n");
    const GameFiles_t debug = mountGameFiles(e2e::host(), {.dir = game, .looseFolders = {root / "loose"}});
    EXPECT_EQ(debug.refused, std::vector<fs::path>{root / "missing"});
    EXPECT_EQ(text("shared.txt"), "listed");
    EXPECT_TRUE(fileSystem->find("shared.txt").has_value()) << "a real file: hot reload can watch it";
}

// Everything the engine reads at run time, found nowhere but in a pack.
TEST_F(Pack, ShadersFontsMaterialsAndModelsLoadFromAPack) {
    ASSERT_TRUE(tool("build " + quoted(root / "engine.pack") + " assets")) << output;
    ASSERT_EQ(mountGameFiles(e2e::host(), {.dir = root}).mounted.size(), 1u);
    ASSERT_FALSE(fileSystem->find("shaders/material_lit.hlsl").has_value()) << "no loose copy";

    auto* assets = e2e::interfaceOf<IAssets>("assets", kAssetsInterface);
    ASSERT_NE(assets, nullptr);
    EXPECT_TRUE(assets->loadMesh("models/robot.glb").has_value());
    EXPECT_TRUE(assets->loadImage("2d/atlas.png").has_value());

    auto drawing = startDrawing(e2e::host(), {.offscreen = true});
    if (!drawing) {
        GTEST_SKIP() << drawing.error();  // no GPU
    }
    EXPECT_NE(drawing->font, kNoFamily) << "fonts/DejaVuSans.ttf";
    // material_unlit includes material_common.hlsli, also from the pack.
    const ShaderId_t shader = drawing->shaders->load("material_unlit", {.kind = EShaderKind::kFragment, .entry = "fragment_main"});
    const MaterialTemplateId_t green = drawing->materials->loadTemplate("materials/test_green.json");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(120);  // a cold cache compiles every shader
    const auto loading = [&] {
        return drawing->shaders->pending() > 0 || drawing->shaders->state(shader).state == EShaderState::kCompiling ||
               drawing->materials->templateInfo(green).state == EMaterialTemplateState::kLoading;
    };
    while (loading() && std::chrono::steady_clock::now() < end) {
        e2e::host().pump();
        pumpDrawing(*drawing);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(drawing->shaders->state(shader).state, EShaderState::kReady) << drawing->shaders->state(shader).error;
    EXPECT_NE(drawing->materials->templateInfo(green).state, EMaterialTemplateState::kFailed) << drawing->materials->templateInfo(green).error;
    EXPECT_NE(drawing->materials->templateInfo(green).state, EMaterialTemplateState::kLoading);
    stopDrawing(*drawing);
}

}  // namespace
