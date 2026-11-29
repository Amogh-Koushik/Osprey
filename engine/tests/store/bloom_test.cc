#include "osprey/store/bloom.h"

#include <string>

#include "gtest/gtest.h"

namespace osprey::store {
namespace {

TEST(BloomTest, UsesXxh3WhoseOutputIsPartOfTheFileFormat) {
  // The XXH3-64 value of empty input with seed 0, from the xxHash specification.
  EXPECT_EQ(FilterHash(""), 0x2D06800538D394C2ULL);
}

TEST(BloomTest, NeverMissesAnAddedKey) {
  BloomFilterBuilder builder(10);
  for (int i = 0; i < 10000; ++i) {
    builder.AddKey("key" + std::to_string(i));
  }
  const std::string filter = builder.Finish();
  for (int i = 0; i < 10000; ++i) {
    ASSERT_TRUE(BloomFilterMayContain(filter, "key" + std::to_string(i))) << i;
  }
}

TEST(BloomTest, FalsePositivesStayNearOnePercentAtTenBitsPerKey) {
  BloomFilterBuilder builder(10);
  for (int i = 0; i < 10000; ++i) {
    builder.AddKey("present" + std::to_string(i));
  }
  const std::string filter = builder.Finish();
  int false_positives = 0;
  for (int i = 0; i < 100000; ++i) {
    false_positives += BloomFilterMayContain(filter, "absent" + std::to_string(i)) ? 1 : 0;
  }
  // Theory gives about 0.82% for 10 bits per key and 7 probes.
  EXPECT_LT(false_positives, 2000) << false_positives;
}

TEST(BloomTest, AnEmptyFilterContainsNothing) {
  BloomFilterBuilder builder(10);
  const std::string filter = builder.Finish();
  EXPECT_FALSE(BloomFilterMayContain(filter, "anything"));
}

TEST(BloomTest, AnUnreadableFilterAnswersMaybeSoNoReadIsWronglySkipped) {
  EXPECT_TRUE(BloomFilterMayContain("", "key"));
  EXPECT_TRUE(BloomFilterMayContain(std::string(8, '\0') + std::string(1, '\x40'), "key"));
}

}  // namespace
}  // namespace osprey::store
