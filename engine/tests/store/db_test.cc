#include "osprey/store/db.h"

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/fault_injection_env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

class DbTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(base_.CreateDir("/data").ok()); }

  DbOptions Options(size_t write_buffer_bytes = size_t{4} << 20) {
    DbOptions options;
    options.env = &env_;
    options.create_if_missing = true;
    options.write_buffer_bytes = write_buffer_bytes;
    return options;
  }

  static std::unique_ptr<Db> Open(const DbOptions& options) {
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(options, "/data/db");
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

  static std::map<std::string, std::string> Scan(Db& db) {
    std::map<std::string, std::string> seen;
    std::unique_ptr<InternalIterator> it = db.NewIterator(ReadOptions{});
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      seen[std::string(it->Key())] = std::string(it->Value());
    }
    EXPECT_TRUE(it->ReadStatus().ok()) << it->ReadStatus();
    return seen;
  }

  MemEnv base_;
  FaultInjectionEnv env_{&base_};
};

TEST_F(DbTest, PutsDeletesAndOverwritesAreVisibleToGet) {
  std::unique_ptr<Db> db = Open(Options());
  ASSERT_NE(db, nullptr);
  ASSERT_TRUE(db->Put(WriteOptions{}, "a", "1").ok());
  ASSERT_TRUE(db->Put(WriteOptions{}, "b", "2").ok());
  ASSERT_TRUE(db->Put(WriteOptions{}, "a", "3").ok());
  ASSERT_TRUE(db->Delete(WriteOptions{}, "b").ok());
  EXPECT_EQ(Get(*db, "a"), "3");
  EXPECT_EQ(Get(*db, "b"), "NOT_FOUND");
  EXPECT_EQ(Get(*db, "c"), "NOT_FOUND");
}

TEST_F(DbTest, ReopeningReplaysTheWriteAheadLog) {
  {
    std::unique_ptr<Db> db = Open(Options());
    ASSERT_TRUE(db->Put(WriteOptions{}, "k1", "v1").ok());
    ASSERT_TRUE(db->Put(WriteOptions{}, "k2", "v2").ok());
    ASSERT_TRUE(db->Delete(WriteOptions{}, "k1").ok());
  }
  std::unique_ptr<Db> db = Open(Options());
  ASSERT_NE(db, nullptr);
  EXPECT_EQ(Get(*db, "k1"), "NOT_FOUND");
  EXPECT_EQ(Get(*db, "k2"), "v2");
}

TEST_F(DbTest, ManyFlushesLeaveEveryValueReadableBeforeAndAfterReopening) {
  std::map<std::string, std::string> expected;
  {
    std::unique_ptr<Db> db = Open(Options(size_t{16} << 10));
    for (int i = 0; i < 3000; ++i) {
      const std::string key = "key" + std::to_string(i % 1000);
      const std::string value =
          std::string(50, static_cast<char>('a' + (i % 26))) + std::to_string(i);
      ASSERT_TRUE(db->Put(WriteOptions{}, key, value).ok());
      expected[key] = value;
    }
    EXPECT_GT(db->NumFilesAtLevel(0), 0);
    for (const auto& [key, value] : expected) {
      ASSERT_EQ(Get(*db, key), value) << key;
    }
  }
  std::unique_ptr<Db> db = Open(Options(size_t{16} << 10));
  ASSERT_NE(db, nullptr);
  for (const auto& [key, value] : expected) {
    ASSERT_EQ(Get(*db, key), value) << key;
  }
  EXPECT_EQ(Scan(*db), expected);
}

TEST_F(DbTest, ATableCacheSmallerThanTheTableCountStillServesEveryTable) {
  DbOptions options = Options(size_t{8} << 10);
  options.max_open_tables = 2;
  std::unique_ptr<Db> db = Open(options);
  for (int i = 0; i < 2000; ++i) {
    ASSERT_TRUE(db->Put(WriteOptions{}, "k" + std::to_string(i), std::string(40, 'v')).ok());
  }
  ASSERT_GT(db->NumFilesAtLevel(0), 2);
  for (int i = 0; i < 2000; i += 7) {
    ASSERT_EQ(Get(*db, "k" + std::to_string(i)), std::string(40, 'v'));
  }
}

TEST_F(DbTest, TheIteratorShowsNewestValuesSkipsDeletionsAndRunsBackward) {
  std::unique_ptr<Db> db = Open(Options(size_t{8} << 10));
  std::map<std::string, std::string> expected;
  for (int round = 0; round < 3; ++round) {
    for (int i = 0; i < 400; ++i) {
      const std::string key = "k" + std::to_string(1000 + i);
      if ((i + round) % 7 == 0) {
        ASSERT_TRUE(db->Delete(WriteOptions{}, key).ok());
        expected.erase(key);
      } else {
        const std::string value = "r" + std::to_string(round) + "-" + std::to_string(i);
        ASSERT_TRUE(db->Put(WriteOptions{}, key, value).ok());
        expected[key] = value;
      }
    }
  }
  EXPECT_EQ(Scan(*db), expected);
  std::unique_ptr<InternalIterator> it = db->NewIterator(ReadOptions{});
  it->SeekToLast();
  for (auto entry = expected.rbegin(); entry != expected.rend(); ++entry) {
    ASSERT_TRUE(it->Valid());
    ASSERT_EQ(it->Key(), entry->first);
    ASSERT_EQ(it->Value(), entry->second);
    it->Prev();
  }
  EXPECT_FALSE(it->Valid());
  it->Seek("k1200");
  ASSERT_TRUE(it->Valid());
  EXPECT_EQ(it->Key(), expected.lower_bound("k1200")->first);
}

TEST_F(DbTest, OpeningWithATableMissingIsDataLossNotMissingKeys) {
  {
    std::unique_ptr<Db> db = Open(Options(size_t{8} << 10));
    for (int i = 0; i < 2000; ++i) {
      ASSERT_TRUE(db->Put(WriteOptions{}, "k" + std::to_string(i), std::string(40, 'v')).ok());
    }
    ASSERT_TRUE(db->WaitForIdle().ok());
  }
  absl::StatusOr<std::vector<std::string>> names = base_.GetChildren("/data/db");
  ASSERT_TRUE(names.ok());
  bool removed = false;
  for (const std::string& name : *names) {
    if (!removed && name.ends_with(".sst")) {
      ASSERT_TRUE(base_.RemoveFile("/data/db/" + name).ok());
      removed = true;
    }
  }
  ASSERT_TRUE(removed);
  EXPECT_EQ(Db::Open(Options(), "/data/db").status().code(), absl::StatusCode::kDataLoss);
}

TEST_F(DbTest, OpeningWithNothingToReplayAddsNoTable) {
  for (int open = 0; open < 3; ++open) {
    std::unique_ptr<Db> db = Open(Options());
    ASSERT_NE(db, nullptr);
    EXPECT_EQ(db->NumFilesAtLevel(0), 0) << "open " << open;
  }
}

TEST_F(DbTest, ABatchIsAppliedAtomically) {
  std::unique_ptr<Db> db = Open(Options());
  WriteBatch batch;
  batch.Put("x", "1");
  batch.Put("y", "2");
  batch.Delete("x");
  ASSERT_TRUE(db->Write(WriteOptions{.sync = true}, &batch).ok());
  EXPECT_EQ(Get(*db, "x"), "NOT_FOUND");
  EXPECT_EQ(Get(*db, "y"), "2");
}

TEST_F(DbTest, ASecondOpenOfTheSameDatabaseIsRefused) {
  const std::unique_ptr<Db> first = Open(Options());
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(Db::Open(Options(), "/data/db").status().code(), absl::StatusCode::kUnavailable);
}

TEST_F(DbTest, ConcurrentWritersAllLand) {
  std::unique_ptr<Db> db = Open(Options(size_t{32} << 10));
  std::vector<std::thread> writers;
  writers.reserve(4);
  for (int t = 0; t < 4; ++t) {
    writers.emplace_back([&db, t] {
      for (int i = 0; i < 500; ++i) {
        const std::string key = "t" + std::to_string(t) + "-" + std::to_string(i);
        EXPECT_TRUE(db->Put(WriteOptions{.sync = i % 10 == 0}, key, key).ok());
      }
    });
  }
  for (std::thread& writer : writers) {
    writer.join();
  }
  for (int t = 0; t < 4; ++t) {
    for (int i = 0; i < 500; ++i) {
      const std::string key = "t" + std::to_string(t) + "-" + std::to_string(i);
      ASSERT_EQ(Get(*db, key), key);
    }
  }
}

TEST_F(DbTest, SyncedWritesSurviveACrash) {
  std::map<std::string, std::string> synced;
  {
    std::unique_ptr<Db> db = Open(Options(size_t{16} << 10));
    for (int i = 0; i < 1500; ++i) {
      const std::string key = "s" + std::to_string(i);
      ASSERT_TRUE(db->Put(WriteOptions{.sync = true}, key, std::to_string(i)).ok());
      synced[key] = std::to_string(i);
    }
    env_.SimulateCrash();
  }
  // The dead Db is gone; the machine comes back up.
  env_.Reboot();
  std::unique_ptr<Db> db = Open(Options(size_t{16} << 10));
  ASSERT_NE(db, nullptr);
  for (const auto& [key, value] : synced) {
    ASSERT_EQ(Get(*db, key), value) << key;
  }
}

}  // namespace
}  // namespace osprey::store
