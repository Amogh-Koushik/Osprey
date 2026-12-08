#include "osprey/store/level_iterator.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/filename.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/table_builder.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/write_batch.h"
#include "test_util.h"

namespace osprey::store {
namespace {

struct InternalKeyLess {
  bool operator()(const std::string& a, const std::string& b) const {
    return InternalKeyComparator{}(a, b) < 0;
  }
};

std::string InternalKey(int i) {
  std::string key;
  AppendInternalKey("k" + std::to_string(100000 + i), 1, ValueType::kValue, key);
  return key;
}

// Tables of one level: consecutive, non-overlapping key ranges, some of them empty.
class LevelIteratorTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(env_.CreateDir("/db").ok()); }

  void Build(const std::vector<int>& sizes) {
    int next = 0;
    std::mt19937_64 random(5);
    for (size_t t = 0; t < sizes.size(); ++t) {
      FileMetaData meta;
      meta.number = t + 1;
      absl::StatusOr<std::unique_ptr<WritableFile>> file =
          env_.NewWritableFile(TableFileName("/db", meta.number));
      ASSERT_TRUE(file.ok());
      TableOptions options;
      options.block_bytes = 256;
      TableBuilder builder(options, file->get());
      for (int i = 0; i < sizes[t]; ++i) {
        const std::string key = InternalKey(next);
        next += 1 + static_cast<int>(random() % 3);
        const std::string value = RandomValue(random, 30);
        builder.Add(key, value);
        model_[key] = value;
        if (meta.smallest.empty()) {
          meta.smallest = key;
        }
        meta.largest = key;
      }
      ASSERT_TRUE(builder.Finish().ok());
      meta.size = builder.FileSize();
      if (sizes[t] > 0) {
        files_.push_back(meta);
      }
    }
  }

  std::unique_ptr<InternalIterator> NewLevel() {
    return NewLevelIterator(files_, ReadOptions{},
                            [this](const FileMetaData& file) { return OpenTable(file); });
  }

  absl::StatusOr<std::shared_ptr<const Table>> OpenTable(const FileMetaData& file) {
    ++opens_;
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> handle =
        env_.NewRandomAccessFile(TableFileName("/db", file.number));
    if (!handle.ok()) {
      return handle.status();
    }
    absl::StatusOr<std::unique_ptr<Table>> table =
        Table::Open(*std::move(handle), file.size, &cache_, file.number);
    if (!table.ok()) {
      return table.status();
    }
    return std::shared_ptr<const Table>(*std::move(table));
  }

  MemEnv env_;
  BlockCache cache_{size_t{16} << 20, 16};
  std::vector<FileMetaData> files_;
  std::map<std::string, std::string, InternalKeyLess> model_;
  int opens_ = 0;
};

TEST_F(LevelIteratorTest, MatchesTheSortedEntriesUnderRandomMovesInBothDirections) {
  Build({40, 1, 120, 7, 0, 60, 33, 2});
  const std::unique_ptr<InternalIterator> it = NewLevel();
  std::mt19937_64 random(EnvOr("OSPREY_TEST_SEED", 8));
  auto expected = model_.end();
  for (int step = 0; step < 5000; ++step) {
    SCOPED_TRACE(testing::Message() << "step " << step);
    const uint64_t move = random() % 6;
    if (move == 0) {
      it->SeekToFirst();
      expected = model_.begin();
    } else if (move == 1) {
      it->SeekToLast();
      expected = std::prev(model_.end());
    } else if (move == 2) {
      const std::string target = InternalKey(static_cast<int>(random() % 700) - 20);
      it->Seek(target);
      expected = model_.lower_bound(target);
    } else if (expected != model_.end() && move < 4) {
      it->Next();
      ++expected;
    } else if (expected != model_.end()) {
      it->Prev();
      expected = expected == model_.begin() ? model_.end() : std::prev(expected);
    }
    ASSERT_EQ(it->Valid(), expected != model_.end());
    if (expected != model_.end()) {
      ASSERT_EQ(it->Key(), expected->first);
      ASSERT_EQ(it->Value(), expected->second);
    }
  }
  EXPECT_TRUE(it->ReadStatus().ok());
}

TEST_F(LevelIteratorTest, ASeekOpensOneTableAndReadsOneDataBlock) {
  Build({200, 200, 200, 200, 200, 200});
  const std::unique_ptr<InternalIterator> it = NewLevel();
  const uint64_t misses = cache_.Misses();
  it->Seek(InternalKey(700));
  ASSERT_TRUE(it->Valid());
  EXPECT_EQ(opens_, 1);
  EXPECT_EQ(cache_.Misses() - misses, 1U);
}

TEST_F(LevelIteratorTest, ATableThatFailsToOpenStopsTheIteratorWithItsError) {
  Build({50, 50, 50});
  ASSERT_TRUE(env_.RemoveFile(TableFileName("/db", 2)).ok());
  const std::unique_ptr<InternalIterator> it = NewLevel();
  int seen = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    ++seen;
  }
  EXPECT_EQ(seen, 50);
  EXPECT_TRUE(absl::IsNotFound(it->ReadStatus())) << it->ReadStatus();
}

TEST_F(LevelIteratorTest, AnEmptyLevelIsNeverValid) {
  const std::unique_ptr<InternalIterator> it = NewLevel();
  it->SeekToFirst();
  EXPECT_FALSE(it->Valid());
  it->Seek(InternalKey(3));
  EXPECT_FALSE(it->Valid());
  EXPECT_TRUE(it->ReadStatus().ok());
}

}  // namespace
}  // namespace osprey::store
