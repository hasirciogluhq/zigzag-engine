#include "engine/core/primitives.hpp"
#include "engine/interface/i_files.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>

namespace {

using namespace zigzag;

bool indicesInRange(const MeshData_t& mesh) {
    return std::ranges::all_of(mesh.indices, [&mesh](uint32_t index) { return index < mesh.vertices.size(); });
}

TEST(Primitives, BoxIsAUnitCubeAroundTheOrigin) {
    const MeshData_t box = makeBoxMesh("box");
    EXPECT_EQ(box.name, "box");
    EXPECT_EQ(box.indices.size(), 36u);  // 6 faces * 2 triangles
    EXPECT_TRUE(indicesInRange(box));
    for (const Vertex_t& vertex : box.vertices) {
        EXPECT_FLOAT_EQ(std::abs(vertex.position.x), 0.5f);
        EXPECT_FLOAT_EQ(std::abs(vertex.position.y), 0.5f);
        EXPECT_FLOAT_EQ(std::abs(vertex.position.z), 0.5f);
        EXPECT_NEAR(glm::length(vertex.normal), 1.0f, 1e-5f);
    }
}

TEST(Primitives, PlaneLiesOnYZeroWithNormalUp) {
    const MeshData_t plane = makePlaneMesh("ground", 20.0f);
    EXPECT_EQ(plane.indices.size(), 6u);
    EXPECT_TRUE(indicesInRange(plane));
    for (const Vertex_t& vertex : plane.vertices) {
        EXPECT_FLOAT_EQ(vertex.position.y, 0.0f);
        EXPECT_FLOAT_EQ(std::abs(vertex.position.x), 20.0f);
        EXPECT_FLOAT_EQ(vertex.normal.y, 1.0f);
    }
}

// Unit tests load no module: the files:: helpers fall back to walking up from the run directory (the repo root).
TEST(FilesFallback, FindsFilesUnderAssetsAndReportsMissingOnes) {
    ASSERT_EQ(files::get(), nullptr);
    const auto font = files::find("fonts/DejaVuSans.ttf");
    ASSERT_TRUE(font.has_value());
    EXPECT_TRUE(std::filesystem::exists(*font));
    EXPECT_TRUE(files::exists("fonts/DejaVuSans.ttf"));
    EXPECT_FALSE(files::find("fonts/no_such_file.ttf").has_value());
    const auto bytes = files::read("fonts/DejaVuSans.ttf");
    ASSERT_TRUE(bytes.has_value()) << bytes.error();
    EXPECT_EQ(bytes->size(), std::filesystem::file_size(*font));
    EXPECT_FALSE(files::read("fonts/no_such_file.ttf").has_value());
}

TEST(FilesFallback, WalksUpFromASubfolder) {
    const std::filesystem::path start = std::filesystem::current_path();
    std::filesystem::current_path(start / "src" / "engine");
    const auto font = files::find("fonts/DejaVuSans.ttf");
    std::filesystem::current_path(start);
    EXPECT_TRUE(font.has_value());
}

TEST(FilesFallback, RefusesPathsOutsideTheMounts) {
    EXPECT_FALSE(files::find("../assets/fonts/DejaVuSans.ttf").has_value());
    EXPECT_FALSE(files::find("fonts/../fonts/DejaVuSans.ttf").has_value());
    EXPECT_FALSE(files::find((std::filesystem::current_path() / "assets" / "fonts" / "DejaVuSans.ttf").generic_string()).has_value());
}

TEST(FilesPaths, OnlyPlainRelativePathsAreSafe) {
    EXPECT_TRUE(files::isSafePath("a.txt"));
    EXPECT_TRUE(files::isSafePath("fonts/DejaVuSans.ttf"));
    EXPECT_TRUE(files::isSafePath("a/b/c..d"));
    EXPECT_FALSE(files::isSafePath(""));
    EXPECT_FALSE(files::isSafePath("/etc/passwd"));
    EXPECT_FALSE(files::isSafePath(".."));
    EXPECT_FALSE(files::isSafePath("a/../b"));
    EXPECT_FALSE(files::isSafePath("a/./b"));
    EXPECT_FALSE(files::isSafePath("a//b"));
    EXPECT_FALSE(files::isSafePath("a/"));
    EXPECT_FALSE(files::isSafePath("a\\b"));
    EXPECT_FALSE(files::isSafePath("C:/Windows"));
}

TEST(FilesPaths, PatternsMatchFileNames) {
    EXPECT_TRUE(files::matches("", "anything"));
    EXPECT_TRUE(files::matches("*", "a.txt"));
    EXPECT_TRUE(files::matches("*.hlsl", "lit.hlsl"));
    EXPECT_FALSE(files::matches("*.hlsl", "lit.hlsl.bak"));
    EXPECT_TRUE(files::matches("a?c", "abc"));
    EXPECT_FALSE(files::matches("a?c", "ac"));
    EXPECT_TRUE(files::matches("*a*b*", "xxaxxbxx"));
    EXPECT_FALSE(files::matches("abc", "abd"));
}

}  // namespace
