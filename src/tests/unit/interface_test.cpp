#include "engine/interface/create_interface.hpp"
#include "engine/interface/module_loader.hpp"

#include <gtest/gtest.h>

namespace {

using namespace zigzag;

// A small interface registered in this executable's own (module-local) registry, as a module would do.
class IGreeter {
public:
    virtual ~IGreeter() = default;
    [[nodiscard]] virtual int answer() const = 0;
};

class CGreeter final : public IGreeter {
public:
    [[nodiscard]] int answer() const override { return 42; }
};

constexpr char kGreeterInterface[] = "Greeter001";

ZIGZAG_EXPOSE_INTERFACE(CGreeter, IGreeter, kGreeterInterface)

TEST(Interface, RegisteredClassIsFoundByName) {
    int code = kInterfaceNotFound;
    auto* greeter = static_cast<IGreeter*>(findLocalInterface(kGreeterInterface, &code));
    ASSERT_NE(greeter, nullptr);
    EXPECT_EQ(code, kInterfaceOk);
    EXPECT_EQ(greeter->answer(), 42);
}

TEST(Interface, SameInstanceEveryTime) {
    int code = 0;
    EXPECT_EQ(findLocalInterface(kGreeterInterface, &code), findLocalInterface(kGreeterInterface, &code));
}

TEST(Interface, UnknownNameGivesNullAndNotFound) {
    int code = kInterfaceOk;
    EXPECT_EQ(findLocalInterface("Greeter999", &code), nullptr);
    EXPECT_EQ(code, kInterfaceNotFound);
}

TEST(Interface, QueryInterfaceCastsAndToleratesANullFactory) {
    EXPECT_NE(queryInterface<IGreeter>(&findLocalInterface, kGreeterInterface), nullptr);
    EXPECT_EQ(queryInterface<IGreeter>(nullptr, kGreeterInterface), nullptr);
}

// Host side: resolveInterface searches every factory added with registerModuleFactory.
TEST(Interface, ResolveSearchesRegisteredFactories) {
    registerModuleFactory(&findLocalInterface);
    EXPECT_NE(queryInterface<IGreeter>(&resolveInterface, kGreeterInterface), nullptr);
    EXPECT_EQ(queryInterface<IGreeter>(&resolveInterface, "Nobody001"), nullptr);
}

TEST(Module, FileNameFollowsThePlatformRule) {
#if defined(_WIN32)
    EXPECT_EQ(moduleFileName("render"), "render.dll");
#elif defined(__APPLE__)
    EXPECT_EQ(moduleFileName("render"), "librender.dylib");
#else
    EXPECT_EQ(moduleFileName("render"), "librender.so");
#endif
}

TEST(Module, LoadingAMissingFileFails) {
    CModule module;
    EXPECT_FALSE(module.load("/no/such/dir/libnothing.dylib"));
    EXPECT_EQ(module.factory(), nullptr);
    EXPECT_EQ(module.getInterface<IGreeter>(kGreeterInterface), nullptr);
}

}  // namespace
