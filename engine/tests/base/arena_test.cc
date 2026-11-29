#include "osprey/base/arena.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

namespace osprey {
namespace {

TEST(ArenaTest, AllocationsKeepTheirContentsAndDoNotOverlap) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  Arena arena;
  std::vector<std::pair<char*, size_t>> allocations;
  allocations.reserve(2000);
  for (int i = 0; i < 2000; ++i) {
    // Mostly small, sometimes larger than a block, as memtable entries are.
    const size_t size = (i % 50 == 0) ? 6000 + (random() % 4000) : 1 + (random() % 200);
    char* bytes = (i % 2 == 0) ? arena.Allocate(size) : arena.AllocateAligned(size);
    for (size_t b = 0; b < size; ++b) {
      bytes[b] = static_cast<char>(i);
    }
    allocations.emplace_back(bytes, size);
  }
  for (size_t i = 0; i < allocations.size(); ++i) {
    const auto [bytes, size] = allocations[i];
    for (size_t b = 0; b < size; ++b) {
      ASSERT_EQ(bytes[b], static_cast<char>(i)) << i;
    }
  }
}

TEST(ArenaTest, AlignedAllocationsAreAlignedForPointers) {
  Arena arena;
  arena.Allocate(3);
  for (int i = 0; i < 100; ++i) {
    const auto address = reinterpret_cast<uintptr_t>(arena.AllocateAligned(1 + (i % 13)));
    EXPECT_EQ(address % alignof(void*), 0U);
  }
}

TEST(ArenaTest, MemoryUsageCoversEveryAllocatedByte) {
  Arena arena;
  size_t requested = 0;
  for (int i = 0; i < 100; ++i) {
    arena.Allocate(100);
    requested += 100;
  }
  arena.Allocate(50000);
  requested += 50000;
  EXPECT_GE(arena.MemoryUsage(), requested);
  // Slack is at most one partly used block per block size class.
  EXPECT_LE(arena.MemoryUsage(), requested + (2 * Arena::kBlockBytes));
}

}  // namespace
}  // namespace osprey
