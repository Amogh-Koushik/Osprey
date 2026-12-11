#include "osprey/index/bitpack.h"

#include <array>
#include <cstdint>
#include <random>
#include <span>
#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace osprey::index {
namespace {

using Block = std::array<uint32_t, kBlockSize>;

Block RandomBlock(std::mt19937_64& random, int width) {
  Block values{};
  const uint64_t limit = uint64_t{1} << width;
  for (uint32_t& value : values) {
    value = static_cast<uint32_t>(random() % limit);
  }
  return values;
}

TEST(BitpackTest, EveryWidthRoundTripsRandomBlocks) {
  std::mt19937_64 random(1);
  for (int width = 0; width <= 32; ++width) {
    for (int trial = 0; trial < 50; ++trial) {
      const Block values = RandomBlock(random, width);
      std::string packed;
      PackBlock(values, width, packed);
      ASSERT_EQ(packed.size(), PackedBytes(width));
      Block decoded{};
      decoded.fill(0xdeadbeef);
      UnpackBlock(width, reinterpret_cast<const uint8_t*>(packed.data()), decoded);
      ASSERT_EQ(decoded, values) << "width " << width;
    }
  }
}

TEST(BitpackTest, MaxBitWidthIsTheWidthOfTheLargestValue) {
  Block values{};
  EXPECT_EQ(MaxBitWidth(values), 0);
  values[77] = 1;
  EXPECT_EQ(MaxBitWidth(values), 1);
  values[3] = 1000;
  EXPECT_EQ(MaxBitWidth(values), 10);
  values[127] = 0xffffffff;
  EXPECT_EQ(MaxBitWidth(values), 32);
}

TEST(BitpackTest, PacksAtTheMaximumValueOfEachWidth) {
  for (int width = 1; width <= 32; ++width) {
    Block values{};
    values.fill(width == 32 ? 0xffffffffU : (1U << width) - 1);
    std::string packed;
    PackBlock(values, width, packed);
    EXPECT_THAT(packed, testing::Each(testing::Eq('\xff'))) << "width " << width;
    Block decoded{};
    UnpackBlock(width, reinterpret_cast<const uint8_t*>(packed.data()), decoded);
    EXPECT_EQ(decoded, values) << "width " << width;
  }
}

// The layout is part of the file format: value i occupies bits [i * width, (i + 1) * width) of
// a little-endian bit stream.
TEST(BitpackTest, LayoutIsALittleEndianBitStream) {
  Block values{};
  values[0] = 0b101;
  values[1] = 0b011;
  values[2] = 0b110;
  std::string packed;
  PackBlock(values, 3, packed);
  // Bits 0-2 hold 101, 3-5 hold 011, 6-8 hold 110: byte 0 is 10 011 101, byte 1 ends in 1.
  EXPECT_EQ(static_cast<uint8_t>(packed[0]), 0b10011101);
  EXPECT_EQ(static_cast<uint8_t>(packed[1]), 0b00000001);
}

TEST(BitpackTest, PackAppendsToExistingBytes) {
  Block values{};
  values.fill(5);
  std::string packed = "header";
  PackBlock(values, 3, packed);
  EXPECT_EQ(packed.size(), 6 + PackedBytes(3));
  EXPECT_EQ(packed.substr(0, 6), "header");
}

}  // namespace
}  // namespace osprey::index
