#include "osprey/store/compaction.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/db.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/fault_injection_env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/version_set.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

// Small sizes so a few thousand writes go through many flushes and compactions.
DbOptions SmallOptions(Env* env) {
  DbOptions options;
  options.env = env;
  options.create_if_missing = true;
  options.write_buffer_bytes = size_t{8} << 10;
  options.level1_max_bytes = uint64_t{64} << 10;
  options.max_file_bytes = uint64_t{16} << 10;
  return options;
}

std::string RandomValue(std::mt19937_64& random, size_t size) {
  std::string value(size, '\0');
  for (char& c : value) {
    c = static_cast<char>('a' + (random() % 26));
  }
  return value;
}

// Runs the filter over one user key's versions, newest first, and returns the kept sequences.
std::vector<SequenceNumber> Kept(VersionFilter& filter,
                                 const std::vector<std::pair<SequenceNumber, ValueType>>& entries) {
  std::vector<SequenceNumber> kept;
  for (const auto& [sequence, type] : entries) {
    if (filter.Next(ParsedInternalKey{.user_key = "k", .sequence = sequence, .type = type}).keep) {
      kept.push_back(sequence);
    }
  }
  return kept;
}

TEST(VersionFilterTest, KeepsVersionsNewerThanTheSnapshotAndTheNewestAtOrBelowIt) {
  const Version empty;
  VersionFilter filter(/*smallest_snapshot=*/6, &empty, /*output_level=*/1);
  EXPECT_EQ(Kept(filter, {{9, ValueType::kValue},
                          {7, ValueType::kValue},
                          {5, ValueType::kValue},
                          {3, ValueType::kValue}}),
            (std::vector<SequenceNumber>{9, 7, 5}));
}

TEST(VersionFilterTest, DropsADeletionAndWhatItHidesWhenNothingLiesBelow) {
  const Version empty;
  VersionFilter filter(/*smallest_snapshot=*/6, &empty, /*output_level=*/1);
  EXPECT_EQ(
      Kept(filter, {{9, ValueType::kValue}, {5, ValueType::kDeletion}, {3, ValueType::kValue}}),
      (std::vector<SequenceNumber>{9}));
}

TEST(VersionFilterTest, KeepsADeletionNewerThanTheSnapshot) {
  const Version empty;
  VersionFilter filter(/*smallest_snapshot=*/6, &empty, /*output_level=*/1);
  EXPECT_EQ(Kept(filter, {{8, ValueType::kDeletion}, {3, ValueType::kValue}}),
            (std::vector<SequenceNumber>{8, 3}));
}

TEST(VersionFilterTest, KeepsADeletionWhileALowerLevelMayHoldTheKey) {
  MemEnv env;
  ASSERT_TRUE(env.CreateDir("/v").ok());
  VersionSet versions("/v", &env);
  ASSERT_TRUE(versions.Recover(/*create_if_missing=*/true).ok());
  VersionEdit edit;
  FileMetaData deep;
  deep.number = 50;
  deep.size = 100;
  AppendInternalKey("a", 1, ValueType::kValue, deep.smallest);
  AppendInternalKey("z", 1, ValueType::kValue, deep.largest);
  edit.new_files.emplace_back(3, deep);
  ASSERT_TRUE(versions.LogAndApply(edit).ok());
  VersionFilter filter(/*smallest_snapshot=*/6, versions.Current().get(), /*output_level=*/1);
  EXPECT_EQ(Kept(filter, {{5, ValueType::kDeletion}, {3, ValueType::kValue}}),
            (std::vector<SequenceNumber>{5}));
}

TEST(VersionFilterTest, StartsEachUserKeyAfresh) {
  const Version empty;
  VersionFilter filter(/*smallest_snapshot=*/6, &empty, /*output_level=*/1);
  EXPECT_TRUE(
      filter.Next(ParsedInternalKey{.user_key = "a", .sequence = 4, .type = ValueType::kValue})
          .keep);
  const VersionFilter::Decision b =
      filter.Next(ParsedInternalKey{.user_key = "b", .sequence = 2, .type = ValueType::kValue});
  EXPECT_TRUE(b.new_user_key);
  EXPECT_TRUE(b.keep);
}

class CompactionTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(base_.CreateDir("/data").ok()); }

  std::unique_ptr<Db> Open() {
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(SmallOptions(&env_), "/data/db");
    EXPECT_TRUE(db.ok()) << db.status();
    return db.ok() ? *std::move(db) : nullptr;
  }

  static std::string Get(Db& db, const std::string& key) {
    absl::StatusOr<std::string> value = db.Get(ReadOptions{}, key);
    if (absl::IsNotFound(value.status())) {
      return "NOT_FOUND";
    }
    EXPECT_TRUE(value.ok()) << value.status();
    return value.ok() ? *value : value.status().ToString();
  }

  static std::map<std::string, std::string> Scan(InternalIterator& it) {
    std::map<std::string, std::string> seen;
    for (it.SeekToFirst(); it.Valid(); it.Next()) {
      seen[std::string(it.Key())] = std::string(it.Value());
    }
    EXPECT_TRUE(it.ReadStatus().ok()) << it.ReadStatus();
    return seen;
  }

  static std::map<std::string, std::string> Scan(Db& db) {
    const std::unique_ptr<InternalIterator> it = db.NewIterator(ReadOptions{});
    return Scan(*it);
  }

  static uint64_t TotalBytes(Db& db) {
    uint64_t total = 0;
    for (int level = 0; level < kNumLevels; ++level) {
      total += db.BytesAtLevel(level);
    }
    return total;
  }

  static int FilesBelowLevel0(Db& db) {
    int files = 0;
    for (int level = 1; level < kNumLevels; ++level) {
      files += db.NumFilesAtLevel(level);
    }
    return files;
  }

  MemEnv base_;
  FaultInjectionEnv env_{&base_};
};

TEST_F(CompactionTest, LevelZeroStaysBoundedAndDataMovesDown) {
  std::mt19937_64 random(11);
  std::map<std::string, std::string> expected;
  {
    std::unique_ptr<Db> db = Open();
    for (int i = 0; i < 6000; ++i) {
      const std::string key = "key" + std::to_string(random() % 4000);
      const std::string value = RandomValue(random, 100);
      ASSERT_TRUE(db->Put(WriteOptions{}, key, value).ok());
      expected[key] = value;
      ASSERT_LE(db->NumFilesAtLevel(0), 12) << "after write " << i;
    }
    ASSERT_TRUE(db->WaitForIdle().ok());
    EXPECT_LT(db->NumFilesAtLevel(0), 4);
    EXPECT_GT(FilesBelowLevel0(*db), 0);
    for (const auto& [key, value] : expected) {
      ASSERT_EQ(Get(*db, key), value) << key;
    }
    EXPECT_EQ(Scan(*db), expected);
  }
  std::unique_ptr<Db> db = Open();
  ASSERT_NE(db, nullptr);
  EXPECT_EQ(Scan(*db), expected);
}

TEST_F(CompactionTest, TheStopTriggerAloneBoundsLevelZero) {
  DbOptions options = SmallOptions(&env_);
  options.l0_slowdown_trigger = 1000;
  options.l0_stop_trigger = 6;
  absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(options, "/data/db");
  ASSERT_TRUE(db.ok()) << db.status();
  std::mt19937_64 random(15);
  for (int i = 0; i < 6000; ++i) {
    ASSERT_TRUE(
        (*db)
            ->Put(WriteOptions{}, "key" + std::to_string(random()), RandomValue(random, 100))
            .ok());
    ASSERT_LE((*db)->NumFilesAtLevel(0), 6) << "after write " << i;
  }
}

TEST_F(CompactionTest, NoReplacedTableOutlivesTheCompactionThatReplacedIt) {
  std::mt19937_64 random(16);
  std::unique_ptr<Db> db = Open();
  for (int i = 0; i < 4000; ++i) {
    ASSERT_TRUE(
        db->Put(WriteOptions{}, "k" + std::to_string(random() % 1500), RandomValue(random, 100))
            .ok());
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  int named = 0;
  for (int level = 0; level < kNumLevels; ++level) {
    named += db->NumFilesAtLevel(level);
  }
  absl::StatusOr<std::vector<std::string>> names = base_.GetChildren("/data/db");
  ASSERT_TRUE(names.ok());
  int on_disk = 0;
  for (const std::string& name : *names) {
    on_disk += name.ends_with(".sst") ? 1 : 0;
  }
  EXPECT_EQ(on_disk, named);
}

TEST_F(CompactionTest, CompactionsAndUncachedScansLeaveTheBlockCacheEmpty) {
  std::mt19937_64 random(17);
  std::unique_ptr<Db> db = Open();
  for (int i = 0; i < 5000; ++i) {
    ASSERT_TRUE(
        db->Put(WriteOptions{}, "k" + std::to_string(random() % 3000), RandomValue(random, 100))
            .ok());
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  ASSERT_GT(FilesBelowLevel0(*db), 0);
  // Every compaction so far read its inputs, and none of those blocks may stay cached.
  EXPECT_EQ(db->BlockCacheBytes(), 0U);
  const std::unique_ptr<InternalIterator> scan = db->NewIterator(ReadOptions{.fill_cache = false});
  int entries = 0;
  for (scan->SeekToFirst(); scan->Valid(); scan->Next()) {
    ++entries;
  }
  EXPECT_GT(entries, 0);
  EXPECT_EQ(db->BlockCacheBytes(), 0U);
  // Point reads do fill it, so the zero above is not an empty cache that never fills.
  for (int i = 0; i < 100; ++i) {
    (void)db->Get(ReadOptions{}, "k" + std::to_string(i));
  }
  EXPECT_GT(db->BlockCacheBytes(), 0U);
}

TEST_F(CompactionTest, TablesAnIteratorKeptAliveAreDeletedOnceItIsGone) {
  std::mt19937_64 random(18);
  std::unique_ptr<Db> db = Open();
  auto write = [&](int count) {
    for (int i = 0; i < count; ++i) {
      ASSERT_TRUE(
          db->Put(WriteOptions{}, "k" + std::to_string(random() % 1500), RandomValue(random, 100))
              .ok());
    }
  };
  write(2000);
  {
    // Holds the current version, so compactions below cannot delete the tables it names.
    const std::unique_ptr<InternalIterator> it = db->NewIterator(ReadOptions{});
    write(4000);
    ASSERT_TRUE(db->WaitForIdle().ok());
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  int named = 0;
  for (int level = 0; level < kNumLevels; ++level) {
    named += db->NumFilesAtLevel(level);
  }
  absl::StatusOr<std::vector<std::string>> names = base_.GetChildren("/data/db");
  ASSERT_TRUE(names.ok());
  int on_disk = 0;
  for (const std::string& name : *names) {
    on_disk += name.ends_with(".sst") ? 1 : 0;
  }
  EXPECT_EQ(on_disk, named);
}

TEST_F(CompactionTest, AnIdleDatabaseDeletesReleasedTablesWithoutBeingAsked) {
  std::mt19937_64 random(19);
  std::unique_ptr<Db> db = Open();
  auto write = [&](int count) {
    for (int i = 0; i < count; ++i) {
      ASSERT_TRUE(
          db->Put(WriteOptions{}, "k" + std::to_string(random() % 1500), RandomValue(random, 100))
              .ok());
    }
  };
  write(2000);
  {
    const std::unique_ptr<InternalIterator> it = db->NewIterator(ReadOptions{});
    write(4000);
    ASSERT_TRUE(db->WaitForIdle().ok());
  }
  // No call into the store from here on: only the background thread can delete the files.
  auto tables_on_disk = [this] {
    int count = 0;
    const absl::StatusOr<std::vector<std::string>> names = base_.GetChildren("/data/db");
    EXPECT_TRUE(names.ok());
    for (const std::string& name : names.value_or(std::vector<std::string>{})) {
      count += name.ends_with(".sst") ? 1 : 0;
    }
    return count;
  };
  int named = 0;
  for (int level = 0; level < kNumLevels; ++level) {
    named += db->NumFilesAtLevel(level);
  }
  for (int attempt = 0; attempt < 60 && tables_on_disk() != named; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  EXPECT_EQ(tables_on_disk(), named);
}

TEST_F(CompactionTest, OverwrittenVersionsAreDropped) {
  std::mt19937_64 random(12);
  std::unique_ptr<Db> db = Open();
  for (int round = 0; round < 50; ++round) {
    for (int i = 0; i < 200; ++i) {
      ASSERT_TRUE(db->Put(WriteOptions{}, "k" + std::to_string(i), RandomValue(random, 100)).ok());
    }
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  // About 1.1 MB was written and about 22 KB is live; without dropping hidden versions the tree
  // would hold all of it.
  EXPECT_LT(TotalBytes(*db), uint64_t{120} << 10);
}

TEST_F(CompactionTest, DeletedKeysStayDeletedAfterTheirValuesMoveDeep) {
  std::mt19937_64 random(13);
  std::unique_ptr<Db> db = Open();
  for (int i = 0; i < 3000; ++i) {
    ASSERT_TRUE(db->Put(WriteOptions{}, "k" + std::to_string(i), RandomValue(random, 100)).ok());
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  ASSERT_GT(db->NumFilesAtLevel(2), 0);
  for (int i = 0; i < 3000; i += 2) {
    ASSERT_TRUE(db->Delete(WriteOptions{}, "k" + std::to_string(i)).ok());
  }
  // Push the deletions through level 1 while the values they hide still sit in level 2.
  for (int i = 0; i < 2000; ++i) {
    ASSERT_TRUE(db->Put(WriteOptions{}, "z" + std::to_string(i), RandomValue(random, 100)).ok());
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  for (int i = 0; i < 3000; ++i) {
    ASSERT_EQ(Get(*db, "k" + std::to_string(i)) == "NOT_FOUND", i % 2 == 0) << i;
  }
  int k_keys = 0;
  for (const auto& [key, value] : Scan(*db)) {
    k_keys += key.starts_with("k") ? 1 : 0;
  }
  EXPECT_EQ(k_keys, 1500);
}

TEST_F(CompactionTest, AnIteratorKeepsItsViewWhileCompactionsReplaceItsFiles) {
  std::mt19937_64 random(14);
  std::unique_ptr<Db> db = Open();
  std::map<std::string, std::string> before;
  for (int i = 0; i < 1000; ++i) {
    const std::string key = "k" + std::to_string(i);
    before[key] = RandomValue(random, 100);
    ASSERT_TRUE(db->Put(WriteOptions{}, key, before[key]).ok());
  }
  const std::unique_ptr<InternalIterator> it = db->NewIterator(ReadOptions{});
  for (int round = 0; round < 5; ++round) {
    for (int i = 0; i < 1000; ++i) {
      const std::string key = "k" + std::to_string(i);
      if (i % 3 == 0) {
        ASSERT_TRUE(db->Delete(WriteOptions{}, key).ok());
      } else {
        ASSERT_TRUE(db->Put(WriteOptions{}, key, RandomValue(random, 100)).ok());
      }
    }
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  EXPECT_EQ(Scan(*it), before);
}

TEST_F(CompactionTest, MatchesAMapUnderRandomPutsDeletesAndBatches) {
  for (const uint64_t seed : {21, 22, 23}) {
    SCOPED_TRACE(testing::Message() << "seed " << seed);
    std::mt19937_64 random(seed);
    const std::string dir = "/data/model" + std::to_string(seed);
    const DbOptions options = SmallOptions(&env_);
    std::map<std::string, std::string> model;
    auto db = Db::Open(options, dir);
    ASSERT_TRUE(db.ok()) << db.status();
    for (int op = 0; op < 20000; ++op) {
      const std::string key = "key" + std::to_string(random() % 3000);
      const uint64_t kind = random() % 10;
      if (kind < 6) {
        const std::string value = RandomValue(random, 10 + (random() % 200));
        ASSERT_TRUE((*db)->Put(WriteOptions{}, key, value).ok());
        model[key] = value;
      } else if (kind < 8) {
        ASSERT_TRUE((*db)->Delete(WriteOptions{}, key).ok());
        model.erase(key);
      } else if (kind < 9) {
        WriteBatch batch;
        for (int j = 0; j < 5; ++j) {
          const std::string batch_key = "key" + std::to_string(random() % 3000);
          if (random() % 2 == 0) {
            const std::string value = RandomValue(random, 50);
            batch.Put(batch_key, value);
            model[batch_key] = value;
          } else {
            batch.Delete(batch_key);
            model.erase(batch_key);
          }
        }
        ASSERT_TRUE((*db)->Write(WriteOptions{}, &batch).ok());
      } else {
        auto found = model.find(key);
        ASSERT_EQ(Get(**db, key), found == model.end() ? "NOT_FOUND" : found->second)
            << "op " << op;
      }
    }
    ASSERT_EQ(Scan(**db), model);
    db->reset();
    db = Db::Open(options, dir);
    ASSERT_TRUE(db.ok()) << db.status();
    ASSERT_EQ(Scan(**db), model);
  }
}

}  // namespace
}  // namespace osprey::store
