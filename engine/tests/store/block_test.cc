#include "osprey/store/block.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/block_builder.h"

namespace osprey::store {
namespace {

struct Bytewise {
  int operator()(std::string_view a, std::string_view b) const { return a.compare(b); }
};

std::map<std::string, std::string> RandomEntries(std::mt19937_64& random, size_t count) {
  std::map<std::string, std::string> entries;
  while (entries.size() < count) {
    // Shared prefixes, as real keys have, exercise the prefix compression.
    const std::string key = "passage/" + std::to_string(random() % 100000);
    entries[key] = std::string(random() % 40, static_cast<char>('a' + (random() % 26)));
  }
  return entries;
}

Block Build(const std::map<std::string, std::string>& entries, int restart_interval) {
  BlockBuilder builder(restart_interval);
  for (const auto& [key, value] : entries) {
    builder.Add(key, value);
  }
  absl::StatusOr<Block> block = Block::FromContents(std::string(builder.Finish()));
  EXPECT_TRUE(block.ok()) << block.status();
  return *std::move(block);
}

class BlockTest : public testing::TestWithParam<int> {};

TEST_P(BlockTest, IteratesEveryEntryForwardAndBackward) {
  std::mt19937_64 random(1);
  const std::map<std::string, std::string> entries = RandomEntries(random, 500);
  const Block block = Build(entries, GetParam());
  BlockIterator<Bytewise> it(&block, Bytewise{});
  it.SeekToFirst();
  for (const auto& [key, value] : entries) {
    ASSERT_TRUE(it.Valid());
    ASSERT_EQ(it.Key(), key);
    ASSERT_EQ(it.Value(), value);
    it.Next();
  }
  EXPECT_FALSE(it.Valid());
  it.SeekToLast();
  for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
    ASSERT_TRUE(it.Valid());
    ASSERT_EQ(it.Key(), entry->first);
    it.Prev();
  }
  EXPECT_FALSE(it.Valid());
  EXPECT_TRUE(it.ReadStatus().ok());
}

TEST_P(BlockTest, SeekFindsTheFirstKeyAtOrAfterTheTarget) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  const std::map<std::string, std::string> entries = RandomEntries(random, 300);
  const Block block = Build(entries, GetParam());
  BlockIterator<Bytewise> it(&block, Bytewise{});
  for (int probe = 0; probe < 1000; ++probe) {
    const std::string target = "passage/" + std::to_string(random() % 110000);
    it.Seek(target);
    const auto expected = entries.lower_bound(target);
    ASSERT_EQ(it.Valid(), expected != entries.end()) << target;
    if (it.Valid()) {
      ASSERT_EQ(it.Key(), expected->first) << target;
    }
  }
}

INSTANTIATE_TEST_SUITE_P(RestartIntervals, BlockTest, testing::Values(1, 16));

TEST(BlockCorruptionTest, ARestartCountLargerThanTheBlockIsDataLoss) {
  BlockBuilder builder(16);
  builder.Add("a", "1");
  std::string contents(builder.Finish());
  contents[contents.size() - 4] = '\x7f';
  EXPECT_EQ(Block::FromContents(contents).status().code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(Block::FromContents("ab").status().code(), absl::StatusCode::kDataLoss);
}

TEST(BlockCorruptionTest, DamagedEntriesStopIterationWithDataLossAndNeverCrash) {
  std::mt19937_64 random(2);
  const std::map<std::string, std::string> entries = RandomEntries(random, 100);
  BlockBuilder builder(16);
  for (const auto& [key, value] : entries) {
    builder.Add(key, value);
  }
  const std::string original(builder.Finish());
  int detected = 0;
  for (size_t position = 0; position + 8 < original.size(); position += 7) {
    std::string damaged = original;
    damaged[position] = static_cast<char>(0xff);
    absl::StatusOr<Block> block = Block::FromContents(damaged);
    if (!block.ok()) {
      ++detected;
      continue;
    }
    BlockIterator<Bytewise> it(&*block, Bytewise{});
    for (it.SeekToFirst(); it.Valid(); it.Next()) {
    }
    it.Seek("passage/5");
    detected += it.ReadStatus().ok() ? 0 : 1;
  }
  // Not every flipped byte is detectable without a checksum (values are free text); the table's
  // CRC32C trailer catches the rest. What matters here is that no input crashes the reader.
  EXPECT_GT(detected, 0);
}

}  // namespace
}  // namespace osprey::store
