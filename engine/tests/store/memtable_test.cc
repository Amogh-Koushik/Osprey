#include "osprey/store/memtable.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

TEST(InternalKeyTest, ParsesWhatItEncodes) {
  std::string key;
  AppendInternalKey("user", 12345, ValueType::kDeletion, key);
  absl::StatusOr<ParsedInternalKey> parsed = ParseInternalKey(key);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->user_key, "user");
  EXPECT_EQ(parsed->sequence, 12345U);
  EXPECT_EQ(parsed->type, ValueType::kDeletion);
}

TEST(InternalKeyTest, RejectsKeysShorterThanTheTagOrWithAnUnknownType) {
  EXPECT_FALSE(ParseInternalKey("short").ok());
  std::string key;
  AppendInternalKey("user", 1, ValueType::kValue, key);
  key.back() = 7;  // the tag is big-endian, so its last byte is the type
  EXPECT_FALSE(ParseInternalKey(key).ok());
}

TEST(InternalKeyTest, OrdersByUserKeyThenNewestSequenceFirst) {
  auto key = [](std::string_view user, uint64_t sequence) {
    std::string out;
    AppendInternalKey(user, sequence, ValueType::kValue, out);
    return out;
  };
  const InternalKeyComparator compare;
  EXPECT_LT(compare(key("a", 1), key("b", 9)), 0);
  EXPECT_LT(compare(key("a", 9), key("a", 1)), 0);
  EXPECT_LT(compare(key("a", 5), key("ab", 5)), 0);
  EXPECT_EQ(compare(key("a", 5), key("a", 5)), 0);
}

TEST(MemTableTest, ReturnsTheNewestVersionVisibleAtASequence) {
  MemTable table;
  table.Add(1, ValueType::kValue, "k", "v1");
  table.Add(2, ValueType::kValue, "k", "v2");
  table.Add(3, ValueType::kDeletion, "k", "");
  table.Add(4, ValueType::kValue, "k", "v4");
  EXPECT_EQ(table.Get("k", 0), std::nullopt);
  EXPECT_EQ(table.Get("k", 1), (MemTable::Lookup{.deleted = false, .value = "v1"}));
  EXPECT_EQ(table.Get("k", 2), (MemTable::Lookup{.deleted = false, .value = "v2"}));
  EXPECT_EQ(table.Get("k", 3), (MemTable::Lookup{.deleted = true, .value = ""}));
  EXPECT_EQ(table.Get("k", 100), (MemTable::Lookup{.deleted = false, .value = "v4"}));
  EXPECT_EQ(table.Get("other", 100), std::nullopt);
  EXPECT_EQ(table.Get("j", 100), std::nullopt);
}

TEST(MemTableTest, MatchesAModelAtRandomSnapshots) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  MemTable table;
  // For each user key, its versions by sequence; nullopt marks a deletion.
  std::map<std::string, std::map<uint64_t, std::optional<std::string>>> model;
  for (uint64_t sequence = 1; sequence <= 5000; ++sequence) {
    const std::string key = "key" + std::to_string(random() % 300);
    if (random() % 4 == 0) {
      table.Add(sequence, ValueType::kDeletion, key, "");
      model[key][sequence] = std::nullopt;
    } else {
      const std::string value = "value" + std::to_string(sequence);
      table.Add(sequence, ValueType::kValue, key, value);
      model[key][sequence] = value;
    }
  }
  for (int probe = 0; probe < 3000; ++probe) {
    const std::string key = "key" + std::to_string(random() % 320);
    const uint64_t snapshot = random() % 5100;
    std::optional<MemTable::Lookup> expected;
    if (auto versions = model.find(key); versions != model.end()) {
      auto newest = versions->second.upper_bound(snapshot);
      if (newest != versions->second.begin()) {
        --newest;
        expected = MemTable::Lookup{.deleted = !newest->second.has_value(),
                                    .value = newest->second.value_or("")};
      }
    }
    ASSERT_EQ(table.Get(key, snapshot), expected) << key << " at " << snapshot;
  }
}

TEST(MemTableTest, IteratesInInternalKeyOrder) {
  MemTable table;
  table.Add(1, ValueType::kValue, "b", "1");
  table.Add(2, ValueType::kValue, "a", "2");
  table.Add(3, ValueType::kValue, "b", "3");
  std::vector<std::pair<std::string, uint64_t>> seen;
  for (MemTable::Iterator it(&table); it.Valid(); it.Next()) {
    const absl::StatusOr<ParsedInternalKey> parsed = ParseInternalKey(it.InternalKey());
    ASSERT_TRUE(parsed.ok());
    seen.emplace_back(std::string(parsed->user_key), parsed->sequence);
  }
  EXPECT_EQ(seen, (std::vector<std::pair<std::string, uint64_t>>{{"a", 2}, {"b", 3}, {"b", 1}}));
}

TEST(MemTableTest, ReportsTheMemoryItHolds) {
  MemTable table;
  const size_t empty = table.ApproximateMemoryUsage();
  table.Add(1, ValueType::kValue, "key", std::string(10000, 'x'));
  EXPECT_GE(table.ApproximateMemoryUsage(), empty + 10000);
}

}  // namespace
}  // namespace osprey::store
