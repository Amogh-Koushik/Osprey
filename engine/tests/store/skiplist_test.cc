#include "osprey/store/skiplist.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <random>
#include <ranges>
#include <set>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "osprey/base/arena.h"

namespace osprey::store {
namespace {

struct Compare {
  int operator()(uint64_t a, uint64_t b) const {
    if (a < b) {
      return -1;
    }
    return a > b ? 1 : 0;
  }
};

using IntSkipList = SkipList<uint64_t, Compare>;

TEST(SkipListTest, AnEmptyListHasNoEntries) {
  Arena arena;
  const IntSkipList list(Compare{}, &arena);
  EXPECT_FALSE(list.Contains(10));
  IntSkipList::Iterator it(&list);
  it.SeekToFirst();
  EXPECT_FALSE(it.Valid());
  it.Seek(100);
  EXPECT_FALSE(it.Valid());
  it.SeekToLast();
  EXPECT_FALSE(it.Valid());
}

TEST(SkipListTest, MatchesAnOrderedSetOnRandomInsertsAndSeeks) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  Arena arena;
  IntSkipList list(Compare{}, &arena);
  std::set<uint64_t> model;
  for (int i = 0; i < 20000; ++i) {
    const uint64_t key = random() % 50000;
    if (model.insert(key).second) {
      list.Insert(key);
    }
  }
  for (uint64_t key = 0; key < 50000; key += 7) {
    ASSERT_EQ(list.Contains(key), model.contains(key)) << key;
  }
  IntSkipList::Iterator it(&list);
  it.SeekToFirst();
  for (const uint64_t expected : model) {
    ASSERT_TRUE(it.Valid());
    ASSERT_EQ(it.CurrentKey(), expected);
    it.Next();
  }
  EXPECT_FALSE(it.Valid());
  it.SeekToLast();
  for (const uint64_t expected : std::views::reverse(model)) {
    ASSERT_TRUE(it.Valid());
    ASSERT_EQ(it.CurrentKey(), expected);
    it.Prev();
  }
  EXPECT_FALSE(it.Valid());
  for (int i = 0; i < 1000; ++i) {
    const uint64_t target = random() % 51000;
    it.Seek(target);
    const auto expected = model.lower_bound(target);
    ASSERT_EQ(it.Valid(), expected != model.end()) << target;
    if (it.Valid()) {
      ASSERT_EQ(it.CurrentKey(), *expected) << target;
    }
  }
}

TEST(SkipListTest, ReadersSeeASortedPrefixWhileOneWriterInserts) {
  Arena arena;
  IntSkipList list(Compare{}, &arena);
  constexpr uint64_t kKeys = 20000;
  std::atomic<bool> done{false};
  std::vector<std::thread> readers;
  readers.reserve(3);
  std::atomic<int> failures{0};
  for (int r = 0; r < 3; ++r) {
    readers.emplace_back([&] {
      while (!done.load(std::memory_order_acquire)) {
        IntSkipList::Iterator it(&list);
        uint64_t previous = 0;
        bool first = true;
        for (it.SeekToFirst(); it.Valid(); it.Next()) {
          // Keys are inserted as multiples of 3, in shuffled order; every visible key must be one
          // of them and the order must be strictly increasing.
          if (it.CurrentKey() % 3 != 0 || (!first && it.CurrentKey() <= previous)) {
            failures.fetch_add(1);
          }
          previous = it.CurrentKey();
          first = false;
        }
      }
    });
  }
  std::vector<uint64_t> keys;
  keys.reserve(kKeys);
  for (uint64_t i = 0; i < kKeys; ++i) {
    keys.push_back(i * 3);
  }
  std::mt19937_64 random(1);
  std::shuffle(keys.begin(), keys.end(), random);
  for (const uint64_t key : keys) {
    list.Insert(key);
  }
  done.store(true, std::memory_order_release);
  for (std::thread& reader : readers) {
    reader.join();
  }
  EXPECT_EQ(failures.load(), 0);
}

}  // namespace
}  // namespace osprey::store
