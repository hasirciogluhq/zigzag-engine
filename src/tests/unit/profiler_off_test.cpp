// The macros in a file built with ZIGZAG_PROFILE_OFF.
#define ZIGZAG_PROFILE_OFF
#include "engine/interface/i_profiler.hpp"

#include <gtest/gtest.h>

namespace {

// A constant expression only when no macro left a call behind.
constexpr bool runCompiledOutMacros() {
    const int value = 3;  // still counts as used
    ZIGZAG_PROFILE_FRAME();
    ZIGZAG_PROFILE_SCOPE("scope");
    ZIGZAG_PROFILE_COUNTER("counter", value);
    ZIGZAG_PROFILE_COUNT("count", value);
    return true;
}

TEST(ProfilerMacrosOff, AreNothing) {
    static_assert(runCompiledOutMacros());
}

}  // namespace
