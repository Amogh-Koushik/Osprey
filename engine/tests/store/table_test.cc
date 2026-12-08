#include "osprey/store/table.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/table_builder.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

std::string Key(std::string_view user_key, SequenceNumber sequence, ValueType type) {
  std::string out;
  AppendInternalKey(user_key, sequence, type, out);
  return out;
}

class TableTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(env_.CreateDir("/db").ok()); }

  // Entries keyed by internal key, in internal key order.
  using Entries =
      std::map<std::string, std::string, decltype([](const std::string& a, const std::string& b) {
                 return InternalKeyComparator{}(a, b) < 0;
               })>;

  static Entries RandomEntries(uint64_t seed, int user_keys) {
    std::mt19937_64 random(seed);
    Entries entries;
    SequenceNumber sequence = 1;
    for (int i = 0; i < user_keys; ++i) {
      const std::string user_key = "p" + std::to_string(1000000 + (i * 7));
      const int versions = 1 + static_cast<int>(random() % 3);
      for (int v = 0; v < versions; ++v) {
        const bool deletion = random() % 5 == 0;
        entries[Key(user_key, sequence++, deletion ? ValueType::kDeletion : ValueType::kValue)] =
            deletion ? "" : std::string(20 + (random() % 200), static_cast<char>('a' + (v % 26)));
      }
    }
    return entries;
  }

  uint64_t Write(const Entries& entries, const std::string& path) {
    absl::StatusOr<std::unique_ptr<WritableFile>> file = env_.NewWritableFile(path);
    EXPECT_TRUE(file.ok());
    TableBuilder builder(TableOptions{}, file->get());
    for (const auto& [key, value] : entries) {
      builder.Add(key, value);
    }
    EXPECT_TRUE(builder.Finish().ok());
    EXPECT_TRUE((*file)->Close().ok());
    return builder.FileSize();
  }

  std::unique_ptr<Table> Open(const std::string& path) {
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = env_.NewRandomAccessFile(path);
    EXPECT_TRUE(file.ok());
    absl::StatusOr<std::unique_ptr<Table>> table =
        Table::Open(*std::move(file), *env_.GetFileSize(path), &cache_, next_file_number_++);
    EXPECT_TRUE(table.ok()) << table.status();
    return table.ok() ? *std::move(table) : nullptr;
  }

  MemEnv env_;
  // Far larger than any test table: blocks hash to shards differently in each process, so with a
  // tight cache one shard can overflow and evict, which made the miss count vary between runs.
  BlockCache cache_{size_t{16} << 20, 16};
  uint64_t next_file_number_ = 1;
};

TEST_F(TableTest, IteratesEveryEntryInOrderAcrossManyBlocks) {
  const Entries entries = RandomEntries(1, 3000);
  const uint64_t size = Write(entries, "/db/000005.sst");
  EXPECT_EQ(size, *env_.GetFileSize("/db/000005.sst"));
  std::unique_ptr<Table> table = Open("/db/000005.sst");
  ASSERT_NE(table, nullptr);
  std::unique_ptr<InternalIterator> it = table->NewIterator(ReadOptions{});
  it->SeekToFirst();
  for (const auto& [key, value] : entries) {
    ASSERT_TRUE(it->Valid());
    ASSERT_EQ(it->Key(), key);
    ASSERT_EQ(it->Value(), value);
    it->Next();
  }
  EXPECT_FALSE(it->Valid());
  EXPECT_TRUE(it->ReadStatus().ok()) << it->ReadStatus();
  it->SeekToLast();
  for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
    ASSERT_TRUE(it->Valid());
    ASSERT_EQ(it->Key(), entry->first);
    it->Prev();
  }
  EXPECT_FALSE(it->Valid());
}

TEST_F(TableTest, SeekLandsOnTheNewestVersionVisibleAtASnapshot) {
  const Entries entries = RandomEntries(2, 2000);
  Write(entries, "/db/000006.sst");
  std::unique_ptr<Table> table = Open("/db/000006.sst");
  ASSERT_NE(table, nullptr);
  std::unique_ptr<InternalIterator> it = table->NewIterator(ReadOptions{});
  std::mt19937_64 random(3);
  for (int probe = 0; probe < 2000; ++probe) {
    const std::string target =
        Key("p" + std::to_string(1000000 + (random() % 15000)), random() % 6000, ValueType::kValue);
    it->Seek(target);
    const auto expected = entries.lower_bound(target);
    ASSERT_EQ(it->Valid(), expected != entries.end());
    if (it->Valid()) {
      ASSERT_EQ(it->Key(), expected->first);
    }
  }
}

TEST_F(TableTest, TheFilterRulesOutAbsentKeysWithoutReadingDataBlocks) {
  Write(RandomEntries(4, 2000), "/db/000007.sst");
  std::unique_ptr<Table> table = Open("/db/000007.sst");
  ASSERT_NE(table, nullptr);
  int may_contain = 0;
  for (int i = 0; i < 10000; ++i) {
    may_contain += table->KeyMayMatch("absent" + std::to_string(i)) ? 1 : 0;
  }
  EXPECT_LT(may_contain, 300);
  EXPECT_TRUE(table->KeyMayMatch("p1000007"));
}

TEST_F(TableTest, AScanWithoutFillCacheLeavesTheCacheEmpty) {
  Write(RandomEntries(6, 2000), "/db/000010.sst");
  std::unique_ptr<Table> table = Open("/db/000010.sst");
  ASSERT_NE(table, nullptr);
  std::unique_ptr<InternalIterator> scan = table->NewIterator(ReadOptions{.fill_cache = false});
  int entries = 0;
  for (scan->SeekToFirst(); scan->Valid(); scan->Next()) {
    ++entries;
  }
  EXPECT_GT(entries, 0);
  EXPECT_EQ(cache_.Usage(), 0U);
  std::unique_ptr<InternalIterator> cached = table->NewIterator(ReadOptions{.fill_cache = true});
  for (cached->SeekToFirst(); cached->Valid(); cached->Next()) {
  }
  EXPECT_GT(cache_.Usage(), 0U);
  const uint64_t misses = cache_.Misses();
  for (cached->SeekToFirst(); cached->Valid(); cached->Next()) {
  }
  EXPECT_EQ(cache_.Misses(), misses);
}

TEST_F(TableTest, AnEmptyTableOpensAndIteratesNothing) {
  Write(Entries{}, "/db/000008.sst");
  std::unique_ptr<Table> table = Open("/db/000008.sst");
  ASSERT_NE(table, nullptr);
  std::unique_ptr<InternalIterator> it = table->NewIterator(ReadOptions{});
  it->SeekToFirst();
  EXPECT_FALSE(it->Valid());
  EXPECT_TRUE(it->ReadStatus().ok());
}

TEST_F(TableTest, AFlippedByteAnywhereIsReportedAndNeverReturnsWrongData) {
  const Entries entries = RandomEntries(5, 400);
  Write(entries, "/db/000009.sst");
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> reader =
      env_.NewRandomAccessFile("/db/000009.sst");
  const uint64_t size = *env_.GetFileSize("/db/000009.sst");
  std::string original(size, '\0');
  original = std::string(*(*reader)->Read(0, size, original.data()));
  int reported = 0;
  for (size_t position = 0; position < original.size(); position += 13) {
    std::string damaged = original;
    damaged[position] = static_cast<char>(damaged[position] ^ 0x5a);
    absl::StatusOr<std::unique_ptr<WritableFile>> out = env_.NewWritableFile("/db/bad.sst");
    ASSERT_TRUE((*out)->Append(damaged).ok());
    ASSERT_TRUE((*out)->Close().ok());
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> file =
        env_.NewRandomAccessFile("/db/bad.sst");
    absl::StatusOr<std::unique_ptr<Table>> table = Table::Open(*std::move(file), size, nullptr, 0);
    if (!table.ok()) {
      EXPECT_EQ(table.status().code(), absl::StatusCode::kDataLoss) << position;
      ++reported;
      continue;
    }
    std::unique_ptr<InternalIterator> it = (*table)->NewIterator(ReadOptions{});
    auto expected = entries.begin();
    for (it->SeekToFirst(); it->Valid(); it->Next(), ++expected) {
      ASSERT_NE(expected, entries.end()) << position;
      ASSERT_EQ(it->Key(), expected->first) << position;
      ASSERT_EQ(it->Value(), expected->second) << position;
    }
    if (!it->ReadStatus().ok()) {
      EXPECT_EQ(it->ReadStatus().code(), absl::StatusCode::kDataLoss) << position;
      ++reported;
    } else {
      // Only the zero padding inside the footer is never read, so changing it changes nothing.
      EXPECT_EQ(expected, entries.end()) << position;
    }
  }
  EXPECT_GT(reported, 0);
}

}  // namespace
}  // namespace osprey::store
