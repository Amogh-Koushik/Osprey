#include "osprey/base/coding.h"

#include <string>
#include <string_view>

#include "gtest/gtest.h"

namespace osprey {
namespace {

TEST(CodingTest, FixedWidthIntegersAreLittleEndian) {
  std::string out;
  AppendFixed32(0x04030201U, out);
  AppendFixed64(0x0807060504030201ULL, out);
  EXPECT_EQ(out, std::string("\x01\x02\x03\x04\x01\x02\x03\x04\x05\x06\x07\x08", 12));
  EXPECT_EQ(DecodeFixed32(out.data()), 0x04030201U);
  EXPECT_EQ(DecodeFixed64(out.data() + 4), 0x0807060504030201ULL);
}

TEST(CodingTest, BigEndianIntegersSortAsBytesInNumericOrder) {
  std::string small;
  std::string large;
  AppendBigEndian64(255, small);
  AppendBigEndian64(256, large);
  EXPECT_EQ(small, std::string("\0\0\0\0\0\0\0\xff", 8));
  EXPECT_LT(small, large);
  EXPECT_EQ(DecodeBigEndian64(large.data()), 256U);
}

TEST(CodingTest, LengthPrefixedStringsRoundTripAndAdvanceTheInput) {
  std::string out;
  AppendLengthPrefixed("key", out);
  AppendLengthPrefixed("", out);
  out += "rest";
  std::string_view input = out;
  EXPECT_EQ(*ConsumeLengthPrefixed(input), "key");
  EXPECT_EQ(*ConsumeLengthPrefixed(input), "");
  EXPECT_EQ(input, "rest");
}

TEST(CodingTest, ALengthPrefixLongerThanTheInputIsDataLoss) {
  std::string_view input(
      "\x05"
      "abc",
      4);
  EXPECT_FALSE(ConsumeLengthPrefixed(input).ok());
  EXPECT_EQ(input.size(), 4U);
}

}  // namespace
}  // namespace osprey
