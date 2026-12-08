#include "osprey/base/varint.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"

namespace osprey {
namespace {

std::string Encode(uint64_t value) {
  std::string out;
  AppendVarint64(value, out);
  return out;
}

TEST(VarintTest, EncodesValuesBelow128AsASingleByte) {
  EXPECT_EQ(Encode(0), std::string("\x00", 1));
  EXPECT_EQ(Encode(1), "\x01");
  EXPECT_EQ(Encode(127), "\x7f");
}

TEST(VarintTest, EncodesLowSevenBitGroupsFirstWithContinuationBits) {
  // 300 = 0b10'0101100: low group 0101100 with the continuation bit (0xac),
  // then 0b10 (0x02).
  EXPECT_EQ(Encode(300), "\xac\x02");
  EXPECT_EQ(Encode(std::numeric_limits<uint64_t>::max()),
            "\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01");
}

TEST(VarintTest, LengthMatchesTheEncodedSize) {
  EXPECT_EQ(Varint64Length(0), 1U);
  EXPECT_EQ(Varint64Length(127), 1U);
  EXPECT_EQ(Varint64Length(128), 2U);
  EXPECT_EQ(Varint64Length(std::numeric_limits<uint64_t>::max()), kMaxVarint64Bytes);
}

TEST(VarintTest, RoundTripsRandomValuesOfEveryBitWidth) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  for (int bits = 0; bits <= 64; ++bits) {
    for (int trial = 0; trial < 100; ++trial) {
      const uint64_t mask = bits == 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
      const uint64_t value = random() & mask;
      const std::string encoded = Encode(value);
      ASSERT_EQ(encoded.size(), Varint64Length(value)) << value;
      std::string_view input = encoded;
      absl::StatusOr<uint64_t> decoded = ConsumeVarint64(input);
      ASSERT_TRUE(decoded.ok()) << decoded.status() << " for " << value;
      ASSERT_EQ(*decoded, value);
      ASSERT_TRUE(input.empty());
    }
  }
}

TEST(VarintTest, ConsumeAdvancesPastOnlyTheBytesItDecoded) {
  const std::string buffer = Encode(300) + Encode(5) + "tail";
  std::string_view input = buffer;

  EXPECT_EQ(*ConsumeVarint64(input), 300U);
  EXPECT_EQ(*ConsumeVarint64(input), 5U);
  EXPECT_EQ(input, "tail");
}

TEST(VarintTest, RejectsEmptyInput) {
  std::string_view input;
  EXPECT_EQ(ConsumeVarint64(input).status().code(), absl::StatusCode::kDataLoss);
}

TEST(VarintTest, RejectsEveryTruncationAndLeavesTheInputUnchanged) {
  const std::string encoded = Encode(std::numeric_limits<uint64_t>::max());
  for (size_t length = 1; length < encoded.size(); ++length) {
    std::string_view input(encoded.data(), length);
    EXPECT_EQ(ConsumeVarint64(input).status().code(), absl::StatusCode::kDataLoss) << length;
    EXPECT_EQ(input.size(), length);
  }
}

TEST(VarintTest, RejectsAnEncodingLongerThanTenBytes) {
  std::string_view input("\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80\x01", 11);
  EXPECT_EQ(ConsumeVarint64(input).status().code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(input.size(), 11U);
}

TEST(VarintTest, RejectsATenthByteThatOverflowsSixtyFourBits) {
  // The tenth byte holds only bit 63, so any value above 1 there does not fit
  // in a uint64_t.
  std::string_view input("\xff\xff\xff\xff\xff\xff\xff\xff\xff\x02", 10);
  EXPECT_EQ(ConsumeVarint64(input).status().code(), absl::StatusCode::kDataLoss);
}

// The fast decoder used by block parsing must agree with ConsumeVarint64 on every input: the
// same value and the same bytes consumed, or no value and the input untouched.
TEST(VarintTest, TryConsumeAgreesWithConsumeOnRandomAndDamagedInputs) {
  std::mt19937_64 random(77);
  for (int trial = 0; trial < 200000; ++trial) {
    std::string bytes;
    if (trial % 3 == 0) {
      AppendVarint64(random() >> (random() % 64), bytes);
    }
    const size_t extra = random() % 12;
    for (size_t i = 0; i < extra; ++i) {
      bytes.push_back(static_cast<char>(random() % 4 == 0 ? 0xff : random()));
    }
    std::string_view slow(bytes);
    std::string_view fast(bytes);
    const absl::StatusOr<uint64_t> expected = ConsumeVarint64(slow);
    const std::optional<uint64_t> actual = TryConsumeVarint64(fast);
    ASSERT_EQ(actual.has_value(), expected.ok()) << trial;
    if (expected.ok() && actual.has_value()) {
      ASSERT_EQ(*actual, *expected) << trial;
    }
    ASSERT_EQ(fast.size(), slow.size()) << trial;
  }
}

}  // namespace
}  // namespace osprey
