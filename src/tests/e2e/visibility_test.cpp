#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_visibility.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <span>
#include <tuple>
#include <vector>

#include <glm/common.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

// 90 degrees vertical, twice as wide as high: at distance d the view is 2d wide each side and d high each side.
constexpr float kAspect = 2.0f;
constexpr uint32_t kAllLayers = ~0u;

glm::mat4 perspective(const glm::vec3& eye, const glm::vec3& forward, float farPlane = 100.0f) {
    return glm::perspectiveRH_ZO(glm::radians(90.0f), kAspect, 0.1f, farPlane) *
           glm::lookAtRH(eye, eye + forward, glm::vec3{0.0f, 1.0f, 0.0f});
}

VisibilityView_t viewFrom(const glm::vec3& eye, const glm::vec3& forward, float farPlane = 100.0f) {
    VisibilityView_t view;
    view.viewProjection = perspective(eye, forward, farPlane);
    view.eye = eye;
    return view;
}

// Looks down -Z from the origin.
VisibilityView_t forwardView() {
    return viewFrom(glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f});
}

Bounds_t cube(const glm::vec3& center, float half = 0.5f) {
    return Bounds_t{center - glm::vec3{half}, center + glm::vec3{half}};
}

VisibilityObject_t object(uint32_t flags = kVisibilityStatic, uint32_t layerMask = kAllLayers) {
    VisibilityObject_t desc;
    desc.flags = flags;
    desc.layerMask = layerMask;
    return desc;
}

std::vector<VisibleItem_t> cullOne(IVisibilityWorld* world, const VisibilityView_t& view) {
    std::vector<std::vector<VisibleItem_t>> results;
    world->cull(std::span<const VisibilityView_t>{&view, 1}, results);
    return results.empty() ? std::vector<VisibleItem_t>{} : results[0];
}

const VisibleItem_t* findItem(const std::vector<VisibleItem_t>& items, VisibilityHandle_t handle) {
    const auto it = std::ranges::find(items, handle, &VisibleItem_t::handle);
    return it == items.end() ? nullptr : &*it;
}

bool sees(const std::vector<VisibleItem_t>& items, VisibilityHandle_t handle) {
    return findItem(items, handle) != nullptr;
}

bool sameItems(const std::vector<VisibleItem_t>& a, const std::vector<VisibleItem_t>& b) {
    return std::ranges::equal(a, b, [](const VisibleItem_t& x, const VisibleItem_t& y) {
        return x.handle == y.handle && x.lod == y.lod && x.userData == y.userData;
    });
}

std::vector<VisibilityHandle_t> sorted(std::vector<VisibilityHandle_t> handles) {
    std::ranges::sort(handles);
    return handles;
}

class Visibility : public testing::Test {
protected:
    void SetUp() override {
        factory = e2e::interfaceOf<IVisibilityFactory>("visibility", kVisibilityFactoryInterface);
        ASSERT_NE(factory, nullptr);
        world = factory->createWorld();
        ASSERT_NE(world, nullptr);
    }

    void TearDown() override {
        if (factory != nullptr && world != nullptr) {
            factory->destroyWorld(world);
        }
    }

    IVisibilityFactory* factory = nullptr;
    IVisibilityWorld* world = nullptr;
};

TEST_F(Visibility, FactoryGivesEachUserItsOwnWorld) {
    IVisibilityWorld* other = factory->createWorld();
    ASSERT_NE(other, nullptr);
    EXPECT_NE(other, world);
    std::ignore = world->add(cube({0.0f, 0.0f, -10.0f}), object());
    EXPECT_EQ(world->count(), 1u);
    EXPECT_EQ(other->count(), 0u);
    EXPECT_TRUE(cullOne(other, forwardView()).empty());
    factory->destroyWorld(other);
}

TEST_F(Visibility, FrustumKeepsInsideAndStraddlingAndDropsOutsideEachPlane) {
    for (const uint32_t flags : {static_cast<uint32_t>(kVisibilityStatic), static_cast<uint32_t>(kVisibilityDynamic)}) {
        IVisibilityWorld* w = factory->createWorld();
        // At z = -10 the view spans x in [-20, 20] and y in [-10, 10].
        const VisibilityHandle_t inside = w->add(cube({0.0f, 0.0f, -10.0f}), object(flags));
        const VisibilityHandle_t left = w->add(cube({-30.0f, 0.0f, -10.0f}), object(flags));
        const VisibilityHandle_t right = w->add(cube({30.0f, 0.0f, -10.0f}), object(flags));
        const VisibilityHandle_t below = w->add(cube({0.0f, -15.0f, -10.0f}), object(flags));
        const VisibilityHandle_t above = w->add(cube({0.0f, 15.0f, -10.0f}), object(flags));
        const VisibilityHandle_t behind = w->add(cube({0.0f, 0.0f, 10.0f}), object(flags));
        const VisibilityHandle_t beyondFar = w->add(cube({0.0f, 0.0f, -150.0f}), object(flags));
        const VisibilityHandle_t straddlesLeft = w->add(Bounds_t{{-25.0f, -1.0f, -11.0f}, {-15.0f, 1.0f, -9.0f}}, object(flags));
        const VisibilityHandle_t aroundEye = w->add(cube(glm::vec3{0.0f}, 1.0f), object(flags));
        const VisibilityHandle_t straddlesFar = w->add(Bounds_t{{-1.0f, -1.0f, -105.0f}, {1.0f, 1.0f, -95.0f}}, object(flags));

        const std::vector<VisibleItem_t> items = cullOne(w, forwardView());
        EXPECT_TRUE(sees(items, inside)) << flags;
        EXPECT_TRUE(sees(items, straddlesLeft)) << flags;
        EXPECT_TRUE(sees(items, aroundEye)) << flags;
        EXPECT_TRUE(sees(items, straddlesFar)) << flags;
        EXPECT_FALSE(sees(items, left)) << flags;
        EXPECT_FALSE(sees(items, right)) << flags;
        EXPECT_FALSE(sees(items, below)) << flags;
        EXPECT_FALSE(sees(items, above)) << flags;
        EXPECT_FALSE(sees(items, behind)) << flags;
        EXPECT_FALSE(sees(items, beyondFar)) << flags;
        EXPECT_EQ(items.size(), 4u) << flags;
        EXPECT_TRUE(std::ranges::is_sorted(items, {}, &VisibleItem_t::handle));
        factory->destroyWorld(w);
    }
}

TEST_F(Visibility, MovingAnObjectUpdatesTheResult) {
    for (const uint32_t flags : {static_cast<uint32_t>(kVisibilityStatic), static_cast<uint32_t>(kVisibilityDynamic)}) {
        IVisibilityWorld* w = factory->createWorld();
        const VisibilityHandle_t box = w->add(cube({30.0f, 0.0f, -10.0f}), object(flags));
        EXPECT_FALSE(sees(cullOne(w, forwardView()), box)) << flags;
        EXPECT_TRUE(w->move(box, cube({0.0f, 0.0f, -10.0f})));  // same grid cell, smaller reach
        EXPECT_TRUE(sees(cullOne(w, forwardView()), box)) << flags;
        EXPECT_TRUE(w->move(box, cube({0.0f, 0.0f, -500.0f})));  // another cell, beyond the far plane
        EXPECT_FALSE(sees(cullOne(w, forwardView()), box)) << flags;
        EXPECT_TRUE(w->move(box, cube({5.0f, 2.0f, -20.0f})));
        EXPECT_TRUE(sees(cullOne(w, forwardView()), box)) << flags;
        EXPECT_FALSE(w->move(box, Bounds_t{{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}})) << "min > max is refused";
        EXPECT_TRUE(sees(cullOne(w, forwardView()), box)) << flags;
        factory->destroyWorld(w);
    }
}

TEST_F(Visibility, RemovedObjectsNeverAppearAndStaleHandlesAreRefused) {
    const VisibilityHandle_t a = world->add(cube({0.0f, 0.0f, -10.0f}), object());
    const VisibilityHandle_t b = world->add(cube({1.0f, 0.0f, -10.0f}), object(kVisibilityDynamic));
    ASSERT_NE(a, 0u);
    ASSERT_NE(b, 0u);
    EXPECT_EQ(world->count(), 2u);

    EXPECT_TRUE(world->remove(a));
    EXPECT_TRUE(world->remove(b));
    EXPECT_EQ(world->count(), 0u);
    EXPECT_TRUE(cullOne(world, forwardView()).empty());
    EXPECT_FALSE(world->remove(a));
    EXPECT_FALSE(world->move(b, cube({0.0f, 0.0f, -10.0f})));
    EXPECT_FALSE(world->contains(a));

    // New objects reuse the slots with new handles; the old handles stay dead.
    const VisibilityHandle_t c = world->add(cube({0.0f, 0.0f, -10.0f}), object());
    const VisibilityHandle_t d = world->add(cube({1.0f, 0.0f, -10.0f}), object(kVisibilityDynamic));
    EXPECT_NE(c, a);
    EXPECT_NE(c, b);
    EXPECT_NE(d, a);
    EXPECT_NE(d, b);
    EXPECT_FALSE(world->contains(a));
    EXPECT_FALSE(world->contains(b));
    EXPECT_FALSE(world->remove(a));
    EXPECT_TRUE(world->contains(c));
    const std::vector<VisibleItem_t> items = cullOne(world, forwardView());
    EXPECT_EQ(items.size(), 2u);
    EXPECT_FALSE(sees(items, a));
    EXPECT_FALSE(sees(items, b));

    EXPECT_FALSE(world->remove(0));
    EXPECT_EQ(world->add(Bounds_t{{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}}, object()), 0u) << "min > max is refused";
    EXPECT_EQ(world->count(), 2u);
}

TEST_F(Visibility, LayersFilter) {
    const VisibilityHandle_t one = world->add(cube({0.0f, 0.0f, -10.0f}), object(kVisibilityStatic, 0b01));
    const VisibilityHandle_t two = world->add(cube({1.0f, 0.0f, -10.0f}), object(kVisibilityDynamic, 0b10));
    VisibilityView_t view = forwardView();

    view.layerMask = 0b01;
    std::vector<VisibleItem_t> items = cullOne(world, view);
    EXPECT_TRUE(sees(items, one));
    EXPECT_FALSE(sees(items, two));

    view.layerMask = 0b10;
    items = cullOne(world, view);
    EXPECT_FALSE(sees(items, one));
    EXPECT_TRUE(sees(items, two));

    view.layerMask = 0b11;
    EXPECT_EQ(cullOne(world, view).size(), 2u);
    view.layerMask = 0b100;
    EXPECT_TRUE(cullOne(world, view).empty());
}

TEST_F(Visibility, FarDistanceCuts) {
    const VisibilityHandle_t nearBox = world->add(cube({0.0f, 0.0f, -20.0f}), object());               // nearest point 19.5 away
    const VisibilityHandle_t farBox = world->add(cube({0.0f, 0.0f, -40.0f}), object(kVisibilityDynamic));  // 39.5
    VisibilityView_t view = forwardView();
    view.farDistance = 30.0f;
    std::vector<VisibleItem_t> items = cullOne(world, view);
    EXPECT_TRUE(sees(items, nearBox));
    EXPECT_FALSE(sees(items, farBox));

    view.farDistance = 0.0f;  // no limit
    items = cullOne(world, view);
    EXPECT_TRUE(sees(items, nearBox));
    EXPECT_TRUE(sees(items, farBox));
}

TEST_F(Visibility, LodPicksByDistanceAndBias) {
    VisibilityObject_t desc = object();
    desc.lodDistances = {10.0f, 50.0f};
    desc.userData = 7;
    const VisibilityHandle_t close = world->add(cube({0.0f, 0.0f, -5.0f}), desc);   // 4.5 away
    const VisibilityHandle_t middle = world->add(cube({0.0f, 0.0f, -20.0f}), desc);  // 19.5
    const VisibilityHandle_t distant = world->add(cube({0.0f, 0.0f, -60.0f}), desc); // 59.5
    const VisibilityHandle_t single = world->add(cube({1.0f, 0.0f, -60.0f}), object());

    const auto lods = [&](float bias) {
        VisibilityView_t view = forwardView();
        view.lodBias = bias;
        const std::vector<VisibleItem_t> items = cullOne(world, view);
        std::array<uint32_t, 4> result{99, 99, 99, 99};
        const std::array<VisibilityHandle_t, 4> handles{close, middle, distant, single};
        for (size_t i = 0; i < handles.size(); ++i) {
            if (const VisibleItem_t* item = findItem(items, handles[i])) {
                result[i] = item->lod;
            }
        }
        return result;
    };
    EXPECT_EQ(lods(1.0f), (std::array<uint32_t, 4>{0, 1, 2, 0}));
    EXPECT_EQ(lods(3.0f), (std::array<uint32_t, 4>{1, 2, 2, 0}));   // 13.5, 58.5, 178.5
    EXPECT_EQ(lods(0.5f), (std::array<uint32_t, 4>{0, 0, 1, 0}));   // 2.25, 9.75, 29.75

    const std::vector<VisibleItem_t> items = cullOne(world, forwardView());
    ASSERT_NE(findItem(items, close), nullptr);
    EXPECT_EQ(findItem(items, close)->userData, 7u);
}

TEST_F(Visibility, OccluderHidesWhatIsBehindItAndNothingElse) {
    // A solid wall 10 m ahead, 10 x 10 m.
    const VisibilityHandle_t wall = world->add(Bounds_t{{-5.0f, -5.0f, -11.0f}, {5.0f, 5.0f, -10.0f}}, object(kVisibilityOccluder));
    const VisibilityHandle_t hidden = world->add(cube({0.0f, 0.0f, -20.0f}), object());
    const VisibilityHandle_t hiddenDynamic = world->add(cube({1.0f, 1.0f, -30.0f}), object(kVisibilityDynamic));
    const VisibilityHandle_t beside = world->add(Bounds_t{{15.0f, -0.5f, -20.5f}, {16.0f, 0.5f, -19.5f}}, object());
    const VisibilityHandle_t inFront = world->add(cube({0.0f, 0.0f, -5.0f}), object());
    const VisibilityHandle_t partlyBehind = world->add(Bounds_t{{4.0f, -0.5f, -20.5f}, {12.0f, 0.5f, -19.5f}}, object());
    const VisibilityHandle_t aboveTheWall = world->add(cube({0.0f, 14.0f, -20.0f}), object(kVisibilityDynamic));

    VisibilityView_t view = forwardView();
    view.occlusion = true;
    const std::vector<VisibleItem_t> items = cullOne(world, view);
    EXPECT_TRUE(sees(items, wall));
    EXPECT_FALSE(sees(items, hidden));
    EXPECT_FALSE(sees(items, hiddenDynamic));
    EXPECT_TRUE(sees(items, beside));
    EXPECT_TRUE(sees(items, inFront));
    EXPECT_TRUE(sees(items, partlyBehind));
    EXPECT_TRUE(sees(items, aboveTheWall));
    EXPECT_EQ(world->stats().occluded, 2u);

    // Without occlusion (the default) everything in the frustum is kept.
    EXPECT_EQ(cullOne(world, forwardView()).size(), 7u);
    EXPECT_EQ(world->stats().occluded, 0u);

    // Seen from the side the wall hides nothing.
    VisibilityView_t side = viewFrom({30.0f, 0.0f, -15.0f}, {-1.0f, 0.0f, 0.0f});
    side.occlusion = true;
    const std::vector<VisibleItem_t> fromSide = cullOne(world, side);
    EXPECT_TRUE(sees(fromSide, hidden));
    EXPECT_TRUE(sees(fromSide, inFront));
}

TEST_F(Visibility, ManyViewsInOneCall) {
    const VisibilityHandle_t north = world->add(cube({0.0f, 0.0f, -10.0f}), object());
    const VisibilityHandle_t south = world->add(cube({0.0f, 0.0f, 10.0f}), object(kVisibilityDynamic));
    const VisibilityHandle_t west = world->add(cube({-10.0f, 0.0f, 0.0f}), object());
    const VisibilityHandle_t east = world->add(cube({10.0f, 0.0f, 0.0f}), object(kVisibilityDynamic));
    const glm::vec3 origin{0.0f};
    const std::array<VisibilityView_t, 4> views{viewFrom(origin, {0.0f, 0.0f, -1.0f}), viewFrom(origin, {0.0f, 0.0f, 1.0f}),
                                                viewFrom(origin, {-1.0f, 0.0f, 0.0f}), viewFrom(origin, {1.0f, 0.0f, 0.0f})};
    std::vector<std::vector<VisibleItem_t>> results;
    world->cull(views, results);
    ASSERT_EQ(results.size(), 4u);
    const std::array<VisibilityHandle_t, 4> expected{north, south, west, east};
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(results[i].size(), 1u) << i;
        EXPECT_EQ(results[i][0].handle, expected[i]) << i;
    }
    EXPECT_EQ(world->stats().visible, 4u);
    EXPECT_GE(world->stats().tested, 4u);
    EXPECT_GE(world->stats().lastCullMs, 0.0);

    // Fewer views next time: the result array follows.
    world->cull(std::span<const VisibilityView_t>{views.data(), 1}, results);
    EXPECT_EQ(results.size(), 1u);
}

TEST_F(Visibility, FlatBoundsWithA2DCamera) {
    // A 2D camera: orthographic, 20 x 20 units around the origin, sprites on z = 0.
    VisibilityView_t view;
    view.viewProjection = glm::orthoRH_ZO(-10.0f, 10.0f, -10.0f, 10.0f, -1.0f, 1.0f);
    const auto sprite = [](float x, float y) { return Bounds_t{{x - 0.5f, y - 0.5f, 0.0f}, {x + 0.5f, y + 0.5f, 0.0f}}; };
    const VisibilityHandle_t onScreen = world->add(sprite(3.0f, -4.0f), object());
    const VisibilityHandle_t onEdge = world->add(sprite(10.2f, 0.0f), object(kVisibilityDynamic));
    const VisibilityHandle_t offScreen = world->add(sprite(15.0f, 0.0f), object(kVisibilityDynamic));
    const std::vector<VisibleItem_t> items = cullOne(world, view);
    EXPECT_TRUE(sees(items, onScreen));
    EXPECT_TRUE(sees(items, onEdge));
    EXPECT_FALSE(sees(items, offScreen));
}

TEST_F(Visibility, SphereBoxAndFrustumQueries) {
    const VisibilityHandle_t a = world->add(cube({0.0f, 0.0f, 0.0f}), object(kVisibilityStatic, 0b01));
    const VisibilityHandle_t b = world->add(cube({5.0f, 0.0f, 0.0f}), object(kVisibilityStatic, 0b01));
    const VisibilityHandle_t c = world->add(cube({0.0f, 0.0f, 0.0f}), object(kVisibilityDynamic, 0b10));
    const VisibilityHandle_t d = world->add(cube({100.0f, 0.0f, 0.0f}), object(kVisibilityDynamic, 0b01));

    std::vector<VisibilityHandle_t> out;
    world->inSphere({0.0f, 0.0f, 0.0f}, 1.0f, 0b01, out);
    EXPECT_EQ(out, (std::vector<VisibilityHandle_t>{a}));
    world->inSphere({0.0f, 0.0f, 0.0f}, 1.0f, kAllLayers, out);
    EXPECT_EQ(out, sorted({a, c}));
    world->inSphere({0.0f, 0.0f, 0.0f}, 5.0f, kAllLayers, out);  // b's nearest point is 4.5 away
    EXPECT_EQ(out, sorted({a, b, c}));

    world->inBox(Bounds_t{{-1.0f, -1.0f, -1.0f}, {6.0f, 1.0f, 1.0f}}, kAllLayers, out);
    EXPECT_EQ(out, sorted({a, b, c}));
    world->inBox(Bounds_t{{-1.0f, -1.0f, -1.0f}, {6.0f, 1.0f, 1.0f}}, 0b10, out);
    EXPECT_EQ(out, (std::vector<VisibilityHandle_t>{c}));
    world->inBox(Bounds_t{{200.0f, 0.0f, 0.0f}, {300.0f, 1.0f, 1.0f}}, kAllLayers, out);
    EXPECT_TRUE(out.empty());

    world->inFrustum(perspective({100.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}), 0b01, out);
    EXPECT_EQ(out, (std::vector<VisibilityHandle_t>{d}));
    world->inFrustum(perspective({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}), 0b10, out);
    EXPECT_EQ(out, (std::vector<VisibilityHandle_t>{c}));
}

// --- many random objects against a brute-force check ---

struct Entry_t {
    VisibilityHandle_t handle = 0;
    Bounds_t bounds;
    uint32_t layerMask = 0;
    bool alive = false;
};

enum class EExpect { kIn, kOut, kEdge };

constexpr float kEdge = 0.01f;  // closer than this to a border: either answer is accepted (float rounding)

std::array<glm::vec4, 6> planesOf(const glm::mat4& m) {
    const auto row = [&m](int i) { return glm::vec4{m[0][i], m[1][i], m[2][i], m[3][i]}; };
    std::array<glm::vec4, 6> planes{row(3) + row(0), row(3) - row(0), row(3) + row(1), row(3) - row(1), row(2), row(3) - row(2)};
    for (glm::vec4& plane : planes) {
        plane /= glm::length(glm::vec3{plane});
    }
    return planes;
}

// Signed distance of the box's most inward corner behind the worst plane (< 0: outside).
float frustumMargin(const std::array<glm::vec4, 6>& planes, const Bounds_t& box) {
    float margin = 1e30f;
    for (const glm::vec4& plane : planes) {
        const glm::vec3 corner{plane.x >= 0.0f ? box.max.x : box.min.x, plane.y >= 0.0f ? box.max.y : box.min.y,
                               plane.z >= 0.0f ? box.max.z : box.min.z};
        margin = std::min(margin, glm::dot(glm::vec3{plane}, corner) + plane.w);
    }
    return margin;
}

float distanceTo(const glm::vec3& point, const Bounds_t& box) {
    return glm::length(point - glm::clamp(point, box.min, box.max));
}

EExpect expectInView(const VisibilityView_t& view, const Entry_t& entry) {
    if ((entry.layerMask & view.layerMask) == 0) {
        return EExpect::kOut;
    }
    bool edge = false;
    if (view.farDistance > 0.0f) {
        const float distance = distanceTo(view.eye, entry.bounds);
        if (distance > view.farDistance + kEdge) return EExpect::kOut;
        edge = distance > view.farDistance - kEdge;
    }
    const float margin = frustumMargin(planesOf(view.viewProjection), entry.bounds);
    if (margin < -kEdge) return EExpect::kOut;
    edge = edge || margin < kEdge;
    return edge ? EExpect::kEdge : EExpect::kIn;
}

uint32_t lodAt(float distance, const std::array<float, kVisibilityMaxLods - 1>& starts) {
    uint32_t lod = 0;
    while (lod < starts.size() && starts[lod] > 0.0f && distance >= starts[lod]) {
        ++lod;
    }
    return lod;
}

// Counts objects the world got wrong (kEdge ones are not counted).
template <typename Expect>
int mismatches(const std::vector<Entry_t>& entries, const std::vector<VisibilityHandle_t>& got, const Expect& expect) {
    int wrong = 0;
    for (const Entry_t& entry : entries) {
        if (!entry.alive) {
            wrong += std::ranges::binary_search(got, entry.handle) ? 1 : 0;
            continue;
        }
        const EExpect expected = expect(entry);
        const bool found = std::ranges::binary_search(got, entry.handle);
        if ((expected == EExpect::kIn && !found) || (expected == EExpect::kOut && found)) {
            ++wrong;
        }
    }
    return wrong;
}

class VisibilityRandom : public Visibility {
protected:
    Bounds_t randomBounds() {
        std::uniform_real_distribution<float> xz(-300.0f, 300.0f);
        std::uniform_real_distribution<float> y(-50.0f, 50.0f);
        std::uniform_real_distribution<float> half(0.1f, 4.0f);
        const glm::vec3 center{xz(rng), y(rng), xz(rng)};
        const glm::vec3 extent{half(rng), half(rng), half(rng)};
        return Bounds_t{center - extent, center + extent};
    }

    void fill(uint32_t count, bool occluders) {
        for (uint32_t i = 0; i < count; ++i) {
            Entry_t entry;
            entry.bounds = randomBounds();
            entry.layerMask = 1u << (rng() % 4);
            entry.alive = true;
            VisibilityObject_t desc = object(i % 2 == 0 ? kVisibilityStatic : kVisibilityDynamic, entry.layerMask);
            if (occluders && i % 10 == 0) {
                desc.flags |= kVisibilityOccluder;
            }
            desc.lodDistances = {20.0f, 80.0f, 200.0f};
            desc.userData = i;
            entry.handle = world->add(entry.bounds, desc);
            ASSERT_NE(entry.handle, 0u);
            entries.push_back(entry);
        }
    }

    std::vector<VisibilityView_t> randomViews(uint32_t count, bool occlusion) {
        std::uniform_real_distribution<float> position(-100.0f, 100.0f);
        std::uniform_real_distribution<float> angle(0.0f, 6.2831853f);
        std::vector<VisibilityView_t> views;
        for (uint32_t i = 0; i < count; ++i) {
            const float a = angle(rng);
            const glm::vec3 eye{position(rng), position(rng) * 0.2f, position(rng)};
            VisibilityView_t view = viewFrom(eye, {std::cos(a), 0.0f, std::sin(a)}, 400.0f);
            view.farDistance = i % 2 == 0 ? 0.0f : 150.0f;
            view.layerMask = i % 3 == 0 ? 0b0101u : kAllLayers;
            view.lodBias = i % 2 == 0 ? 1.0f : 1.5f;
            view.occlusion = occlusion;
            views.push_back(view);
        }
        return views;
    }

    // Every view's result against the brute-force answer, LODs included.
    void checkCull(const std::vector<VisibilityView_t>& views) {
        std::vector<std::vector<VisibleItem_t>> results;
        world->cull(views, results);
        ASSERT_EQ(results.size(), views.size());
        for (size_t v = 0; v < views.size(); ++v) {
            const VisibilityView_t& view = views[v];
            ASSERT_TRUE(std::ranges::is_sorted(results[v], {}, &VisibleItem_t::handle));
            std::vector<VisibilityHandle_t> got;
            for (const VisibleItem_t& item : results[v]) {
                got.push_back(item.handle);
            }
            EXPECT_EQ(mismatches(entries, got, [&](const Entry_t& e) { return expectInView(view, e); }), 0) << "view " << v;

            const std::array<float, kVisibilityMaxLods - 1> starts{20.0f, 80.0f, 200.0f};
            int wrongLods = 0;
            for (const VisibleItem_t& item : results[v]) {
                const Entry_t& entry = entries[item.userData];
                const float distance = distanceTo(view.eye, entry.bounds) * view.lodBias;
                const uint32_t expected = lodAt(distance, starts);
                const bool clear = lodAt(distance - kEdge, starts) == expected && lodAt(distance + kEdge, starts) == expected;
                wrongLods += clear && item.lod != expected ? 1 : 0;
            }
            EXPECT_EQ(wrongLods, 0) << "view " << v;
        }
    }

    void checkQueries() {
        std::uniform_real_distribution<float> position(-250.0f, 250.0f);
        std::vector<VisibilityHandle_t> got;
        for (int i = 0; i < 5; ++i) {
            const glm::vec3 center{position(rng), position(rng) * 0.1f, position(rng)};
            const uint32_t mask = i % 2 == 0 ? kAllLayers : 0b0011u;

            world->inSphere(center, 50.0f, mask, got);
            EXPECT_EQ(mismatches(entries, got, [&](const Entry_t& e) {
                if ((e.layerMask & mask) == 0) return EExpect::kOut;
                const float distance = distanceTo(center, e.bounds);
                return distance < 50.0f - kEdge ? EExpect::kIn : distance > 50.0f + kEdge ? EExpect::kOut : EExpect::kEdge;
            }), 0);

            const Bounds_t box{center - glm::vec3{40.0f, 20.0f, 60.0f}, center + glm::vec3{40.0f, 20.0f, 60.0f}};
            world->inBox(box, mask, got);
            EXPECT_EQ(mismatches(entries, got, [&](const Entry_t& e) {
                const bool overlap = box.min.x <= e.bounds.max.x && e.bounds.min.x <= box.max.x && box.min.y <= e.bounds.max.y &&
                                     e.bounds.min.y <= box.max.y && box.min.z <= e.bounds.max.z && e.bounds.min.z <= box.max.z;
                return (e.layerMask & mask) != 0 && overlap ? EExpect::kIn : EExpect::kOut;
            }), 0);

            const glm::mat4 frustum = perspective(center, {0.0f, 0.0f, -1.0f}, 200.0f);
            world->inFrustum(frustum, mask, got);
            EXPECT_EQ(mismatches(entries, got, [&](const Entry_t& e) {
                if ((e.layerMask & mask) == 0) return EExpect::kOut;
                const float margin = frustumMargin(planesOf(frustum), e.bounds);
                return margin > kEdge ? EExpect::kIn : margin < -kEdge ? EExpect::kOut : EExpect::kEdge;
            }), 0);
        }
    }

    std::mt19937 rng{1234};
    std::vector<Entry_t> entries;
};

TEST_F(VisibilityRandom, TenThousandObjectsMatchABruteForceCheck) {
    fill(10000, false);
    ASSERT_EQ(world->count(), 10000u);
    EXPECT_EQ(world->stats().staticObjects, 5000u);
    EXPECT_EQ(world->stats().dynamicObjects, 5000u);
    const std::vector<VisibilityView_t> views = randomViews(6, false);
    checkCull(views);
    checkQueries();
    EXPECT_LT(world->stats().tested, 6u * 10000u) << "the BVH and the grid skip most objects";

    // Move a fifth of the objects (static and dynamic), remove a tenth, check again.
    for (size_t i = 0; i < entries.size(); i += 5) {
        entries[i].bounds = randomBounds();
        ASSERT_TRUE(world->move(entries[i].handle, entries[i].bounds));
    }
    for (size_t i = 3; i < entries.size(); i += 10) {
        ASSERT_TRUE(world->remove(entries[i].handle));
        entries[i].alive = false;
    }
    EXPECT_EQ(world->count(), 9000u);
    checkCull(views);
    checkQueries();
}

TEST_F(VisibilityRandom, ResultsAreIdenticalAcrossCallsAndWorkerCounts) {
    fill(3000, true);
    const std::vector<VisibilityView_t> views = randomViews(8, true);
    std::vector<std::vector<VisibleItem_t>> first;
    std::vector<std::vector<VisibleItem_t>> again;
    world->cull(views, first);
    world->cull(views, again);
    ASSERT_EQ(first.size(), views.size());
    ASSERT_EQ(again.size(), views.size());
    for (size_t v = 0; v < views.size(); ++v) {
        EXPECT_TRUE(sameItems(first[v], again[v])) << "view " << v;
    }

    IThreads* threads = e2e::threads();
    if (threads == nullptr) {
        GTEST_SKIP() << "threads.dll missing";
    }
    std::vector<std::vector<VisibleItem_t>> oneWorker;
    threads->configure(ThreadsConfig_t{.workers = 1});
    world->cull(views, oneWorker);
    threads->configure(ThreadsConfig_t{.workers = 4});  // as the test host started it
    ASSERT_EQ(oneWorker.size(), views.size());
    for (size_t v = 0; v < views.size(); ++v) {
        EXPECT_TRUE(sameItems(first[v], oneWorker[v])) << "view " << v;
    }
}

// Nearest and farthest view depth (clip w of a perspective view) of the box's corners.
std::array<float, 2> depthRange(const glm::mat4& viewProjection, const Bounds_t& box) {
    std::array<float, 2> range{1e30f, -1e30f};
    for (int corner = 0; corner < 8; ++corner) {
        const glm::vec4 point{(corner & 1) != 0 ? box.max.x : box.min.x, (corner & 2) != 0 ? box.max.y : box.min.y,
                              (corner & 4) != 0 ? box.max.z : box.min.z, 1.0f};
        const float depth = (viewProjection * point).w;
        range[0] = std::min(range[0], depth);
        range[1] = std::max(range[1], depth);
    }
    return range;
}

TEST_F(VisibilityRandom, OcclusionOnlyDropsObjectsBehindAnOccluder) {
    fill(3000, true);
    const std::vector<VisibilityView_t> withOcclusion = randomViews(6, true);
    std::vector<VisibilityView_t> without = withOcclusion;
    for (VisibilityView_t& view : without) {
        view.occlusion = false;
    }
    std::vector<std::vector<VisibleItem_t>> culled;
    std::vector<std::vector<VisibleItem_t>> all;
    world->cull(withOcclusion, culled);
    world->cull(without, all);
    ASSERT_EQ(culled.size(), withOcclusion.size());
    for (size_t v = 0; v < withOcclusion.size(); ++v) {
        const glm::mat4& matrix = withOcclusion[v].viewProjection;
        // Occlusion only ever removes: every result is a subset of the result without it.
        for (const VisibleItem_t& item : culled[v]) {
            EXPECT_TRUE(sees(all[v], item.handle)) << "view " << v;
        }
        // An object entirely nearer than the nearest point of every occluder in view is never hidden.
        float nearestOccluder = 1e30f;
        for (const VisibleItem_t& item : all[v]) {
            if (item.userData % 10 == 0) {  // fill() flags every 10th object as an occluder
                nearestOccluder = std::min(nearestOccluder, depthRange(matrix, entries[item.userData].bounds)[0]);
            }
        }
        for (const VisibleItem_t& item : all[v]) {
            if (depthRange(matrix, entries[item.userData].bounds)[1] < nearestOccluder) {
                EXPECT_TRUE(sees(culled[v], item.handle)) << "view " << v;
            }
        }
    }
}

}  // namespace
