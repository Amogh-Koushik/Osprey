#include "osprey/store/block_cache.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/block.h"
#include "osprey/store/block_builder.h"

namespace osprey::store {
namespace {

std::shared_ptr<const Block> MakeBlock(size_t value_bytes) {
  BlockBuilder builder(16);
  builder.Add("key", std::string(value_bytes, 'v'));
  absl::StatusOr<Block> block = Block::FromContents(std::string(builder.Finish()));
  return std::make_shared<const Block>(*std::move(block));
}

TEST(BlockCacheTest, ReturnsWhatWasInsertedUntilEvicted) {
  BlockCache cache(1 << 20, 1);
  const std::shared_ptr<const Block> block = MakeBlock(100);
  cache.Insert({.file = 1, .offset = 0}, block);
  EXPECT_EQ(cache.Lookup({.file = 1, .offset = 0}), block);
  EXPECT_EQ(cache.Lookup({.file = 1, .offset = 4096}), nullptr);
  EXPECT_EQ(cache.Lookup({.file = 2, .offset = 0}), nullptr);
}

TEST(BlockCacheTest, EvictsTheLeastRecentlyUsedBlockOnceOverCapacity) {
  const size_t block_bytes = MakeBlock(1000)->Size();
  BlockCache cache(3 * block_bytes, 1);
  cache.Insert({.file = 1, .offset = 0}, MakeBlock(1000));
  cache.Insert({.file = 1, .offset = 1}, MakeBlock(1000));
  cache.Insert({.file = 1, .offset = 2}, MakeBlock(1000));
  // Touch block 0 so block 1 becomes the least recently used.
  EXPECT_NE(cache.Lookup({.file = 1, .offset = 0}), nullptr);
  cache.Insert({.file = 1, .offset = 3}, MakeBlock(1000));
  EXPECT_NE(cache.Lookup({.file = 1, .offset = 0}), nullptr);
  EXPECT_EQ(cache.Lookup({.file = 1, .offset = 1}), nullptr);
  EXPECT_NE(cache.Lookup({.file = 1, .offset = 2}), nullptr);
  EXPECT_NE(cache.Lookup({.file = 1, .offset = 3}), nullptr);
  EXPECT_LE(cache.Usage(), 3 * block_bytes);
}

TEST(BlockCacheTest, AnEvictedBlockStaysAliveWhileAReaderHoldsIt) {
  const size_t block_bytes = MakeBlock(1000)->Size();
  BlockCache cache(block_bytes, 1);
  cache.Insert({.file = 1, .offset = 0}, MakeBlock(1000));
  const std::shared_ptr<const Block> held = cache.Lookup({.file = 1, .offset = 0});
  cache.Insert({.file = 1, .offset = 1}, MakeBlock(1000));
  EXPECT_EQ(cache.Lookup({.file = 1, .offset = 0}), nullptr);
  ASSERT_NE(held, nullptr);
  EXPECT_EQ(held->Size(), block_bytes);
}

TEST(BlockCacheTest, CountsHitsAndMisses) {
  BlockCache cache(1 << 20, 16);
  cache.Insert({.file = 7, .offset = 0}, MakeBlock(10));
  static_cast<void>(cache.Lookup({.file = 7, .offset = 0}));
  static_cast<void>(cache.Lookup({.file = 7, .offset = 1}));
  EXPECT_EQ(cache.Hits(), 1U);
  EXPECT_EQ(cache.Misses(), 1U);
}

TEST(BlockCacheTest, StaysWithinCapacityUnderConcurrentUse) {
  const size_t block_bytes = MakeBlock(200)->Size();
  BlockCache cache(100 * block_bytes, 16);
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&cache, t] {
      for (uint64_t i = 0; i < 2000; ++i) {
        const BlockCache::Key key{.file = static_cast<uint64_t>(t), .offset = i % 300};
        if (cache.Lookup(key) == nullptr) {
          cache.Insert(key, MakeBlock(200));
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  // Each of the 16 shards may exceed its share by at most one block while inserting.
  EXPECT_LE(cache.Usage(), (100 * block_bytes) + (16 * block_bytes));
}

}  // namespace
}  // namespace osprey::store
