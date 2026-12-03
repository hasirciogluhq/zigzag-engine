#include "engine/interface/i_assets.hpp"
#include "engine/interface/i_threads.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace {

using namespace zigzag;

// assets.dll on the 2D fixtures in assets/2d/:
//   atlas.png         64 x 32, eight 16 x 16 tiles in 4 columns; tile i is RGBA (10 + 30i, 200 - 20i, 50, 255)
//   hero.json         Aseprite, "hash" frames (6 frames, tags idle / walk / back / jump, slices panel / hitbox)
//   hero_array.json   the same sheet with "array" frames
//   items.json        TexturePacker hash: coin (pivot 0.5, 1) and gem (rotated, trimmed)
//   level.tmj         4 x 3 orthogonal map, external tiles.tsj, a group with a base64 layer and an object layer
//   hex.tmj           2 x 2 flat-top hexagonal map with an embedded tileset
//   bad_*             one broken file per loader
class Assets2D : public testing::Test {
protected:
    void SetUp() override {
        assets = e2e::interfaceOf<IAssets>("assets", kAssetsInterface);
        ASSERT_NE(assets, nullptr);
    }

    // Pumps the main queue until done() has run (or gives up).
    static void pumpUntil(const int& calls) {
        for (int i = 0; i < 1000 && calls == 0; ++i) {
            e2e::threads()->waitAll();
            e2e::threads()->pumpMain();
        }
    }

    IAssets* assets = nullptr;
};

template <typename Result>
struct Delivery_t {
    int calls = 0;
    bool onMain = false;
    Result result = std::unexpected(std::string{"not delivered"});
};

template <typename Result>
void receive(const Result& result, void* user) {
    auto* delivery = static_cast<Delivery_t<Result>*>(user);
    ++delivery->calls;
    delivery->onMain = e2e::threads()->isMainThread();
    delivery->result = result;
}

std::array<uint8_t, 4> pixel(const Image_t& image, uint32_t x, uint32_t y) {
    const std::size_t at = (static_cast<std::size_t>(y) * image.width + x) * 4;
    return {image.pixels[at], image.pixels[at + 1], image.pixels[at + 2], image.pixels[at + 3]};
}

std::vector<int> images(const anim::FrameClip_t& clip) {
    std::vector<int> out;
    for (const anim::Frame_t& frame : clip.frames) {
        out.push_back(frame.image);
    }
    return out;
}

void expectRect(const PixelRect_t& rect, int32_t x, int32_t y, int32_t width, int32_t height) {
    EXPECT_EQ(rect.x, x);
    EXPECT_EQ(rect.y, y);
    EXPECT_EQ(rect.width, width);
    EXPECT_EQ(rect.height, height);
}

// The hero sheet, whichever frame layout it came from.
void expectHero(const Atlas_t& atlas) {
    EXPECT_EQ(atlas.imagePath, "2d/atlas.png");
    ASSERT_NE(atlas.image, nullptr);
    EXPECT_EQ(atlas.image->width, 64u);

    ASSERT_EQ(atlas.frames.size(), 6u);
    EXPECT_EQ(atlas.frames[0].name, "stand.png");  // file order, not alphabetical
    EXPECT_EQ(atlas.frames[1].name, "blink.png");
    EXPECT_EQ(atlas.frames[5].name, "jump.png");
    EXPECT_FLOAT_EQ(atlas.frames[1].duration, 0.15f);
    const AtlasFrame_t& trimmed = atlas.frames[4];
    expectRect(trimmed.rect, 0, 16, 12, 14);
    EXPECT_EQ(trimmed.offset, glm::ivec2(2, 1));
    EXPECT_EQ(trimmed.sourceSize, glm::ivec2(16, 16));
    EXPECT_EQ(trimmed.pivot, glm::vec2(0.5f, 0.5f));
    EXPECT_FALSE(trimmed.rotated);

    ASSERT_EQ(atlas.clips.size(), 4u);
    const anim::FrameClip_t& idle = atlas.clips[0];
    EXPECT_EQ(idle.name, "idle");
    EXPECT_EQ(images(idle), (std::vector<int>{0, 1}));
    EXPECT_EQ(idle.mode, anim::EFrameLoop::kLoop);
    EXPECT_FLOAT_EQ(idle.frames[0].duration, 0.1f);
    EXPECT_FLOAT_EQ(idle.frames[1].duration, 0.15f);

    EXPECT_EQ(images(atlas.clips[1]), (std::vector<int>{2, 3, 4}));
    EXPECT_EQ(atlas.clips[1].mode, anim::EFrameLoop::kPingPong);

    const anim::FrameClip_t& back = atlas.clips[2];
    EXPECT_EQ(images(back), (std::vector<int>{3, 2, 1, 0}));
    EXPECT_EQ(back.mode, anim::EFrameLoop::kLoop);
    EXPECT_FLOAT_EQ(back.frames[0].duration, 0.2f);

    EXPECT_EQ(images(atlas.clips[3]), (std::vector<int>{5}));
    EXPECT_EQ(atlas.clips[3].mode, anim::EFrameLoop::kOnce);

    ASSERT_EQ(atlas.slices.size(), 2u);
    const AtlasSlice_t& panel = atlas.slices[0];
    EXPECT_EQ(panel.name, "panel");
    ASSERT_EQ(panel.keys.size(), 2u);
    EXPECT_EQ(panel.keys[0].frame, 0);  // sorted by frame
    expectRect(panel.keys[0].bounds, 0, 0, 16, 16);
    EXPECT_TRUE(panel.keys[0].hasNineSlice);
    EXPECT_EQ(panel.keys[0].nineSlice.left, 4);
    EXPECT_EQ(panel.keys[0].nineSlice.top, 3);
    EXPECT_EQ(panel.keys[0].nineSlice.right, 4);
    EXPECT_EQ(panel.keys[0].nineSlice.bottom, 4);
    EXPECT_TRUE(panel.keys[0].hasPivot);
    EXPECT_EQ(panel.keys[0].pivot, glm::ivec2(8, 15));
    EXPECT_EQ(panel.keys[1].frame, 2);
    EXPECT_FALSE(panel.keys[1].hasNineSlice);
    EXPECT_FALSE(panel.keys[1].hasPivot);
    EXPECT_EQ(atlas.slices[1].name, "hitbox");
    EXPECT_EQ(atlas.slices[1].data, "solid");
}

TEST_F(Assets2D, ImageDecodesToRgba8) {
    const auto image = assets->loadImage("2d/atlas.png");
    ASSERT_TRUE(image.has_value()) << image.error();
    EXPECT_EQ((*image)->path, "2d/atlas.png");
    EXPECT_EQ((*image)->width, 64u);
    EXPECT_EQ((*image)->height, 32u);
    ASSERT_EQ((*image)->pixels.size(), 64u * 32u * 4u);
    EXPECT_EQ(pixel(**image, 0, 0), (std::array<uint8_t, 4>{10, 200, 50, 255}));     // tile 0
    EXPECT_EQ(pixel(**image, 20, 5), (std::array<uint8_t, 4>{40, 180, 50, 255}));    // tile 1
    EXPECT_EQ(pixel(**image, 50, 20), (std::array<uint8_t, 4>{220, 60, 50, 255}));   // tile 7
}

TEST_F(Assets2D, SamePathIsLoadedOnce) {
    const auto first = assets->loadImage("2d/atlas.png");
    const auto second = assets->loadImage("2d/atlas.png");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(first->get(), second->get());

    const auto atlas = assets->loadAtlas("2d/hero.json");
    const auto again = assets->loadAtlas("2d/hero.json");
    ASSERT_TRUE(atlas.has_value()) << atlas.error();
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(atlas->get(), again->get());
    EXPECT_EQ((*atlas)->image.get(), first->get()) << "the sheet is shared with loadImage";

    const auto map = assets->loadTilemap("2d/level.tmj");
    const auto mapAgain = assets->loadTilemap("2d/level.tmj");
    ASSERT_TRUE(map.has_value()) << map.error();
    ASSERT_TRUE(mapAgain.has_value());
    EXPECT_EQ(map->get(), mapAgain->get());
    EXPECT_EQ((*map)->tilesets[0].image.get(), first->get());
}

TEST_F(Assets2D, AsepriteHashAtlasWithTagsAndSlices) {
    const auto atlas = assets->loadAtlas("2d/hero.json");
    ASSERT_TRUE(atlas.has_value()) << atlas.error();
    EXPECT_EQ((*atlas)->path, "2d/hero.json");
    expectHero(**atlas);
}

TEST_F(Assets2D, TexturePackerAtlasWithPivotAndRotation) {
    const auto atlas = assets->loadAtlas("2d/items.json");
    ASSERT_TRUE(atlas.has_value()) << atlas.error();
    EXPECT_EQ((*atlas)->imagePath, "2d/atlas.png");  // "./atlas.png" resolved
    ASSERT_EQ((*atlas)->frames.size(), 2u);
    EXPECT_TRUE((*atlas)->clips.empty());
    EXPECT_TRUE((*atlas)->slices.empty());

    const AtlasFrame_t& coin = (*atlas)->frames[0];
    EXPECT_EQ(coin.name, "coin.png");
    expectRect(coin.rect, 32, 16, 16, 16);
    EXPECT_EQ(coin.pivot, glm::vec2(0.5f, 1.0f));
    EXPECT_FLOAT_EQ(coin.duration, 0.1f);

    const AtlasFrame_t& gem = (*atlas)->frames[1];
    EXPECT_TRUE(gem.rotated);
    expectRect(gem.rect, 48, 16, 14, 10);  // as stored in the sheet: turned, so w and h swap
    EXPECT_EQ(gem.offset, glm::ivec2(3, 1));
    EXPECT_EQ(gem.sourceSize, glm::ivec2(16, 16));
    EXPECT_EQ(gem.pivot, glm::vec2(0.25f, 0.75f));
}

TEST_F(Assets2D, TiledMapWithExternalTilesetGroupsAndObjects) {
    const auto loaded = assets->loadTilemap("2d/level.tmj");
    ASSERT_TRUE(loaded.has_value()) << loaded.error();
    const Tilemap_t& map = **loaded;
    EXPECT_EQ(map.grid.type, math2d::EGrid::kOrthogonal);
    EXPECT_EQ(map.grid.tileSize, glm::vec2(16.0f, 16.0f));
    EXPECT_EQ(map.size, glm::ivec2(4, 3));
    EXPECT_NEAR(map.background.r, 16.0f / 255.0f, 1e-5f);
    EXPECT_NEAR(map.background.b, 48.0f / 255.0f, 1e-5f);
    EXPECT_FLOAT_EQ(map.background.a, 1.0f);

    ASSERT_EQ(map.properties.size(), 3u);
    EXPECT_EQ(map.properties[0].type, EPropertyType::kFloat);
    EXPECT_DOUBLE_EQ(map.properties[0].number, 9.5);
    EXPECT_EQ(map.properties[1].text, "calm.ogg");
    EXPECT_EQ(map.properties[2].type, EPropertyType::kFile);
    EXPECT_EQ(map.properties[2].text, "2d/maps/level2.tmj");

    ASSERT_EQ(map.tilesets.size(), 1u);
    const Tileset_t& tiles = map.tilesets[0];
    EXPECT_EQ(tiles.name, "tiles");
    EXPECT_EQ(tiles.source, "2d/tiles.tsj");
    EXPECT_EQ(tiles.imagePath, "2d/atlas.png");
    EXPECT_EQ(tiles.firstGid, 1u);
    EXPECT_EQ(tiles.tileCount, 8);
    EXPECT_EQ(tiles.columns, 4);
    EXPECT_EQ(tiles.tileOffset, glm::ivec2(0, 2));
    expectRect(tileImageRect(tiles, 6), 32, 16, 16, 16);

    ASSERT_EQ(tiles.tiles.size(), 3u);
    EXPECT_EQ(tiles.tiles[0].id, 1);  // sorted by id
    ASSERT_EQ(tiles.tiles[0].animation.size(), 2u);
    EXPECT_EQ(tiles.tiles[0].animation[1].tile, 2);
    EXPECT_FLOAT_EQ(tiles.tiles[0].animation[0].duration, 0.2f);
    EXPECT_FLOAT_EQ(tiles.tiles[0].animation[1].duration, 0.3f);
    EXPECT_FALSE(tiles.tiles[0].collision);
    EXPECT_EQ(tiles.tiles[1].id, 4);
    EXPECT_TRUE(tiles.tiles[1].collision);  // the "collision" property
    EXPECT_EQ(tiles.tiles[1].properties.size(), 2u);
    EXPECT_EQ(tiles.tiles[2].id, 5);
    EXPECT_EQ(tiles.tiles[2].type, "ledge");
    EXPECT_TRUE(tiles.tiles[2].collision);  // drawn collision shapes
    ASSERT_EQ(tiles.tiles[2].collisionShapes.size(), 1u);
    EXPECT_EQ(tiles.tiles[2].collisionShapes[0].position, glm::vec2(0.0f, 8.0f));
    EXPECT_EQ(tiles.tiles[2].collisionShapes[0].size, glm::vec2(16.0f, 8.0f));

    ASSERT_EQ(map.layers.size(), 3u);  // the group is flattened
    const MapLayer_t& ground = map.layers[0];
    EXPECT_EQ(ground.name, "ground");
    EXPECT_EQ(ground.type, ELayerType::kTiles);
    EXPECT_EQ(ground.group, "");
    ASSERT_EQ(ground.cells.size(), 12u);
    EXPECT_EQ(ground.cells[0].gid, 1u);
    EXPECT_EQ(ground.cells[0].tileset, 0);
    EXPECT_EQ(ground.cells[0].tile, 0);
    EXPECT_EQ(ground.cells[7].tile, 7);
    EXPECT_EQ(ground.cells[8].gid, 0u);
    EXPECT_EQ(ground.cells[8].tileset, -1);
    EXPECT_TRUE(ground.cells[9].flipX);
    EXPECT_EQ(ground.cells[9].gid, 1u);
    EXPECT_TRUE(ground.cells[10].flipY);
    EXPECT_FALSE(ground.cells[10].flipX);
    EXPECT_EQ(ground.cells[10].tile, 1);
    EXPECT_TRUE(ground.cells[11].flipDiagonal);
    EXPECT_EQ(ground.cells[11].tile, 2);

    const MapLayer_t& deco = map.layers[1];  // base64, inside group "world"
    EXPECT_EQ(deco.name, "deco");
    EXPECT_EQ(deco.group, "world");
    EXPECT_FLOAT_EQ(deco.opacity, 0.25f);
    EXPECT_EQ(deco.offset, glm::vec2(8.0f, 4.0f));
    EXPECT_EQ(deco.parallax, glm::vec2(0.5f, 1.0f));
    ASSERT_EQ(deco.cells.size(), 12u);
    EXPECT_EQ(deco.cells[5].tile, 5);
    EXPECT_EQ(deco.cells[11].tile, 6);
    EXPECT_TRUE(deco.cells[11].flipX);
    EXPECT_EQ(std::ranges::count_if(deco.cells, [](const TileCell_t& cell) { return cell.gid != 0; }), 2);

    const MapLayer_t& things = map.layers[2];
    EXPECT_EQ(things.type, ELayerType::kObjects);
    EXPECT_EQ(things.offset, glm::vec2(10.0f, 4.0f));
    ASSERT_EQ(things.objects.size(), 4u);
    const MapObject_t& spawn = things.objects[0];
    EXPECT_EQ(spawn.name, "spawn");
    EXPECT_EQ(spawn.shape, EObjectShape::kPoint);
    EXPECT_EQ(spawn.position, glm::vec2(24.0f, 40.0f));
    ASSERT_EQ(spawn.properties.size(), 1u);
    EXPECT_EQ(spawn.properties[0].type, EPropertyType::kInt);
    EXPECT_DOUBLE_EQ(spawn.properties[0].number, 2.0);
    EXPECT_EQ(spawn.properties[0].text, "2");
    EXPECT_EQ(things.objects[1].shape, EObjectShape::kRect);
    EXPECT_EQ(things.objects[1].type, "solid");
    EXPECT_EQ(things.objects[1].size, glm::vec2(32.0f, 16.0f));
    EXPECT_EQ(things.objects[2].shape, EObjectShape::kPolygon);
    ASSERT_EQ(things.objects[2].points.size(), 3u);
    EXPECT_EQ(things.objects[2].points[2], glm::vec2(8.0f, 12.0f));
    const MapObject_t& coin = things.objects[3];
    EXPECT_EQ(coin.shape, EObjectShape::kTile);
    EXPECT_EQ(coin.tile.tile, 2);
    EXPECT_TRUE(coin.tile.flipX);
    EXPECT_FLOAT_EQ(coin.rotation, 45.0f);
    EXPECT_FALSE(coin.visible);
}

TEST_F(Assets2D, BadFilesFailWithAUsefulError) {
    const auto missing = assets->loadImage("2d/no_such.png");
    ASSERT_FALSE(missing.has_value());
    EXPECT_NE(missing.error().find("2d/no_such.png"), std::string::npos) << missing.error();

    const auto image = assets->loadImage("2d/bad_image.png");
    ASSERT_FALSE(image.has_value());
    EXPECT_NE(image.error().find("cannot decode"), std::string::npos) << image.error();

    const auto broken = assets->loadAtlas("2d/bad_atlas.json");
    ASSERT_FALSE(broken.has_value());
    EXPECT_NE(broken.error().find("2d/bad_atlas.json"), std::string::npos) << broken.error();
    EXPECT_NE(broken.error().find("not valid JSON"), std::string::npos) << broken.error();

    const auto outside = assets->loadAtlas("2d/bad_atlas_bounds.json");
    ASSERT_FALSE(outside.has_value());
    EXPECT_NE(outside.error().find("outside the sheet"), std::string::npos) << outside.error();

    const auto notAnAtlas = assets->loadAtlas("2d/level.tmj");
    ASSERT_FALSE(notAnAtlas.has_value());
    EXPECT_NE(notAnAtlas.error().find("frames"), std::string::npos) << notAnAtlas.error();

    const auto compressed = assets->loadTilemap("2d/bad_compressed.tmj");
    ASSERT_FALSE(compressed.has_value());
    EXPECT_NE(compressed.error().find("zlib"), std::string::npos) << compressed.error();
    EXPECT_NE(compressed.error().find("not supported"), std::string::npos) << compressed.error();

    EXPECT_FALSE(assets->loadTilemap("2d/no_such.tmj").has_value());
    EXPECT_FALSE(assets->loadTilemap("2d/bad_compressed.tmj").has_value()) << "failures are not cached";
}

// hero_array.json and hex.tmj are only loaded here, so the first requests really go through a job.
TEST_F(Assets2D, AsyncLoadsDeliverOnTheMainThread) {
    Delivery_t<AtlasResult_t> atlas;
    assets->loadAtlasAsync("2d/hero_array.json", &receive<AtlasResult_t>, &atlas);
    Delivery_t<TilemapResult_t> map;
    assets->loadTilemapAsync("2d/hex.tmj", &receive<TilemapResult_t>, &map);
    Delivery_t<ImageResult_t> image;
    assets->loadImageAsync("2d/atlas.png", &receive<ImageResult_t>, &image);
    Delivery_t<TilemapResult_t> bad;
    assets->loadTilemapAsync("2d/bad_compressed.tmj", &receive<TilemapResult_t>, &bad);
    EXPECT_EQ(atlas.calls + map.calls + image.calls + bad.calls, 0) << "nothing is delivered inside the call";

    pumpUntil(atlas.calls);
    pumpUntil(map.calls);
    pumpUntil(image.calls);
    pumpUntil(bad.calls);
    EXPECT_EQ(atlas.calls, 1);
    EXPECT_EQ(map.calls, 1);
    EXPECT_EQ(image.calls, 1);
    EXPECT_EQ(bad.calls, 1);
    EXPECT_TRUE(atlas.onMain && map.onMain && image.onMain && bad.onMain);

    ASSERT_TRUE(atlas.result.has_value()) << atlas.result.error();
    expectHero(**atlas.result);
    ASSERT_TRUE(image.result.has_value()) << image.result.error();
    EXPECT_EQ((*atlas.result)->image.get(), image.result->get()) << "a job's image joins the cache";
    ASSERT_FALSE(bad.result.has_value());
    EXPECT_NE(bad.result.error().find("zlib"), std::string::npos);

    ASSERT_TRUE(map.result.has_value()) << map.result.error();
    const Tilemap_t& hex = **map.result;
    EXPECT_EQ(hex.grid.type, math2d::EGrid::kHexFlat);
    EXPECT_EQ(hex.grid.tileSize, glm::vec2(16.0f, 14.0f));
    EXPECT_FLOAT_EQ(hex.grid.hexSide, 8.0f);
    EXPECT_FALSE(hex.grid.staggerOdd);
    ASSERT_EQ(hex.tilesets.size(), 1u);
    EXPECT_EQ(hex.tilesets[0].name, "embedded");
    EXPECT_EQ(hex.tilesets[0].source, "");
    EXPECT_EQ(hex.tilesets[0].firstGid, 3u);
    ASSERT_EQ(hex.layers.size(), 1u);
    ASSERT_EQ(hex.layers[0].cells.size(), 4u);
    EXPECT_EQ(hex.layers[0].cells[0].tile, 0);
    EXPECT_FALSE(hex.layers[0].cells[0].rotateHex120);
    EXPECT_TRUE(hex.layers[0].cells[3].rotateHex120);
    EXPECT_EQ(hex.layers[0].cells[3].gid, 3u);

    // The async result is the cached object: the synchronous call returns the same pointer.
    const auto sync = assets->loadTilemap("2d/hex.tmj");
    ASSERT_TRUE(sync.has_value());
    EXPECT_EQ(sync->get(), map.result->get());

    // A cached asset is still delivered later, on the main thread.
    Delivery_t<TilemapResult_t> cached;
    assets->loadTilemapAsync("2d/hex.tmj", &receive<TilemapResult_t>, &cached);
    EXPECT_EQ(cached.calls, 0);
    pumpUntil(cached.calls);
    ASSERT_EQ(cached.calls, 1);
    ASSERT_TRUE(cached.result.has_value());
    EXPECT_EQ(cached.result->get(), map.result->get());
}

}  // namespace
