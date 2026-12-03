#include "engine/interface/wire.hpp"

#include <gtest/gtest.h>

namespace {

using namespace zigzag;

TEST(Wire, NumbersAreLittleEndian) {
    std::vector<uint8_t> bytes;
    wire::put<uint8_t>(bytes, 0xAB);
    wire::put<uint16_t>(bytes, 0x1234);
    wire::put<uint32_t>(bytes, 0xDEADBEEF);
    EXPECT_EQ(bytes, (std::vector<uint8_t>{0xAB, 0x34, 0x12, 0xEF, 0xBE, 0xAD, 0xDE}));

    wire::CReader reader{bytes};
    EXPECT_EQ(reader.take<uint8_t>(), 0xAB);
    EXPECT_EQ(reader.take<uint16_t>(), 0x1234);
    EXPECT_EQ(reader.take<uint32_t>(), 0xDEADBEEFu);
    EXPECT_TRUE(reader.ok());
}

TEST(Wire, TextAndBytesRoundTrip) {
    std::vector<uint8_t> bytes;
    wire::putText(bytes, "merhaba ğ");
    wire::putText(bytes, "");
    const std::vector<uint8_t> tail{1, 2, 3};
    wire::putBytes(bytes, tail);

    wire::CReader reader{bytes};
    EXPECT_EQ(reader.takeText(), "merhaba ğ");
    EXPECT_EQ(reader.takeText(), "");
    const std::span<const uint8_t> rest = reader.rest();
    EXPECT_EQ((std::vector<uint8_t>{rest.begin(), rest.end()}), tail);
    EXPECT_TRUE(reader.ok());
    EXPECT_TRUE(reader.rest().empty());
    EXPECT_TRUE(reader.ok()) << "asking for what is left is never an error";
}

TEST(Wire, ReadingPastTheEndGivesZeroAndFails) {
    const std::vector<uint8_t> bytes{7, 9};
    wire::CReader reader{bytes};
    EXPECT_EQ(reader.take<uint8_t>(), 7);
    EXPECT_EQ(reader.take<uint32_t>(), 0u) << "one byte is left, four were asked for";
    EXPECT_FALSE(reader.ok());
    EXPECT_EQ(reader.take<uint8_t>(), 0) << "and nothing can be read after a failure";
    EXPECT_EQ(reader.takeText(), "");
}

TEST(Wire, ATextLengthLargerThanThePacketFails) {
    const std::vector<uint8_t> bytes{0xFF, 0xFF, 'a', 'b'};  // claims 65535 characters
    wire::CReader reader{bytes};
    EXPECT_EQ(reader.takeText(), "");
    EXPECT_FALSE(reader.ok());
}

}  // namespace
