#include "osprey/store/snapshot.h"

#include <unistd.h>

#include <atomic>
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
#include "osprey/store/env.h"
#include "osprey/store/fault_injection_env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/posix_env.h"
#include "osprey/store/version_edit.h"

namespace osprey::store {
namespace {

DbOptions SmallOptions(Env* env) {
  DbOptions options;
  options.env = env;
  options.create_if_missing = true;
  options.write_buffer_bytes = size_t{8} << 10;
  options.level1_max_bytes = uint64_t{64} << 10;
  options.max_file_bytes = uint64_t{16} << 10;
  return options;
}

class SnapshotTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(base_.CreateDir("/data").ok()); }

  std::unique_ptr<Db> Open(const std::string& dir) {
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(SmallOptions(&env_), dir);
    EXPECT_TRUE(db.ok()) << db.status();
    return db.ok() ? *std::move(db) : nullptr;
  }

  static std::string Get(Db& db, const std::string& key, const Snapshot* snapshot = nullptr) {
    absl::StatusOr<std::string> value = db.Get(ReadOptions{.snapshot = snapshot}, key);
    if (absl::IsNotFound(value.status())) {
      return "NOT_FOUND";
    }
    EXPECT_TRUE(value.ok()) << value.status();
    return value.ok() ? *value : value.status().ToString();
  }

  static std::map<std::string, std::string> Scan(Db& db, const Snapshot* snapshot = nullptr) {
    std::map<std::string, std::string> seen;
    const std::unique_ptr<InternalIterator> it = db.NewIterator(ReadOptions{.snapshot = snapshot});
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      seen[std::string(it->Key())] = std::string(it->Value());
    }
    EXPECT_TRUE(it->ReadStatus().ok()) << it->ReadStatus();
    return seen;
  }

  static uint64_t TotalBytes(Db& db) {
    uint64_t total = 0;
    for (int level = 0; level < kNumLevels; ++level) {
      total += db.BytesAtLevel(level);
    }
    return total;
  }

  MemEnv base_;
  FaultInjectionEnv env_{&base_};
};

TEST_F(SnapshotTest, ASnapshotKeepsItsViewThroughOverwritesDeletesFlushesAndCompactions) {
  std::unique_ptr<Db> db = Open("/data/db");
  std::map<std::string, std::string> at_snapshot;
  for (int i = 0; i < 500; ++i) {
    const std::string key = "k" + std::to_string(i);
    ASSERT_TRUE(db->Put(WriteOptions{}, key, "old" + std::to_string(i)).ok());
    at_snapshot[key] = "old" + std::to_string(i);
  }
  const Snapshot* snapshot = db->GetSnapshot();
  for (int round = 0; round < 20; ++round) {
    for (int i = 0; i < 500; ++i) {
      const std::string key = "k" + std::to_string(i);
      if (i % 4 == 0) {
        ASSERT_TRUE(db->Delete(WriteOptions{}, key).ok());
      } else {
        ASSERT_TRUE(db->Put(WriteOptions{}, key, "new" + std::to_string(round)).ok());
      }
    }
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  ASSERT_GT(db->NumFilesAtLevel(1) + db->NumFilesAtLevel(2), 0);
  for (const auto& [key, value] : at_snapshot) {
    ASSERT_EQ(Get(*db, key, snapshot), value) << key;
  }
  EXPECT_EQ(Scan(*db, snapshot), at_snapshot);
  EXPECT_EQ(Get(*db, "k0"), "NOT_FOUND");
  EXPECT_EQ(Get(*db, "k1"), "new19");
  db->ReleaseSnapshot(snapshot);
}

TEST_F(SnapshotTest, SeveralSnapshotsEachSeeTheirOwnMoment) {
  std::unique_ptr<Db> db = Open("/data/db");
  std::vector<const Snapshot*> snapshots;
  for (int version = 0; version < 5; ++version) {
    for (int i = 0; i < 300; ++i) {
      ASSERT_TRUE(
          db->Put(WriteOptions{}, "k" + std::to_string(i), "v" + std::to_string(version)).ok());
    }
    snapshots.push_back(db->GetSnapshot());
  }
  // Releasing a middle snapshot must not disturb the others.
  db->ReleaseSnapshot(snapshots[2]);
  ASSERT_TRUE(db->WaitForIdle().ok());
  for (const int version : {0, 1, 3, 4}) {
    for (int i = 0; i < 300; i += 13) {
      ASSERT_EQ(Get(*db, "k" + std::to_string(i), snapshots[version]),
                "v" + std::to_string(version));
    }
  }
  for (const int version : {0, 1, 3, 4}) {
    db->ReleaseSnapshot(snapshots[version]);
  }
}

TEST_F(SnapshotTest, ReleasingTheSnapshotLetsCompactionDropOldVersions) {
  std::mt19937_64 random(31);
  std::unique_ptr<Db> db = Open("/data/db");
  std::map<std::string, std::string> last_round;
  auto write_round = [&] {
    for (int i = 0; i < 200; ++i) {
      std::string value(100, '\0');
      for (char& c : value) {
        c = static_cast<char>('a' + (random() % 26));
      }
      ASSERT_TRUE(db->Put(WriteOptions{}, "k" + std::to_string(i), value).ok());
      last_round["k" + std::to_string(i)] = value;
    }
  };
  write_round();
  const std::map<std::string, std::string> first_round = last_round;
  const Snapshot* snapshot = db->GetSnapshot();
  for (int round = 0; round < 30; ++round) {
    write_round();
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  ASSERT_EQ(Scan(*db, snapshot), first_round);
  const uint64_t held = TotalBytes(*db);
  db->ReleaseSnapshot(snapshot);
  // Overwrites alone would stay in level 1, under its target, and never reach the versions the
  // snapshot kept in level 2. New keys between the old ones grow level 1 past its target, so
  // its files compact into level 2 across the whole key range, and with the snapshot gone the
  // hidden versions are dropped there.
  std::map<std::string, std::string> expected = last_round;
  for (int i = 0; i < 200; ++i) {
    for (int j = 0; j < 16; ++j) {
      const std::string key = "k" + std::to_string(i) + "-" + std::to_string(j);
      std::string value(100, '\0');
      for (char& c : value) {
        c = static_cast<char>('a' + (random() % 26));
      }
      ASSERT_TRUE(db->Put(WriteOptions{}, key, value).ok());
      expected[key] = value;
    }
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  // Measured: about 440 KB while the snapshot was held, about 245 KB after (roughly the live
  // data, 3400 keys of compressed 100-byte values, plus level 0). Kept versions would add 440.
  EXPECT_GT(held, uint64_t{300} << 10);
  EXPECT_LT(TotalBytes(*db), uint64_t{300} << 10);
  EXPECT_EQ(Scan(*db), expected);
}

TEST_F(SnapshotTest, ACheckpointOpensAsADatabaseWithExactlyTheDataAtCheckpointTime) {
  std::map<std::string, std::string> at_checkpoint;
  std::unique_ptr<Db> db = Open("/data/db");
  for (int i = 0; i < 2000; ++i) {
    const std::string key = "k" + std::to_string(i % 700);
    const std::string value = "v" + std::to_string(i);
    ASSERT_TRUE(db->Put(WriteOptions{}, key, value).ok());
    at_checkpoint[key] = value;
  }
  ASSERT_TRUE(db->Delete(WriteOptions{}, "k5").ok());
  at_checkpoint.erase("k5");
  ASSERT_TRUE(db->Checkpoint("/data/checkpoint").ok());
  for (int i = 0; i < 1000; ++i) {
    ASSERT_TRUE(db->Put(WriteOptions{}, "k" + std::to_string(i), "after").ok());
  }
  ASSERT_TRUE(db->WaitForIdle().ok());
  std::unique_ptr<Db> copy = Open("/data/checkpoint");
  ASSERT_NE(copy, nullptr);
  EXPECT_EQ(Scan(*copy), at_checkpoint);
  EXPECT_EQ(Get(*db, "k5"), "after");
}

TEST_F(SnapshotTest, ACheckpointSurvivesACrashRightAfterItIsTaken) {
  std::map<std::string, std::string> expected;
  {
    std::unique_ptr<Db> db = Open("/data/db");
    for (int i = 0; i < 1500; ++i) {
      const std::string key = "k" + std::to_string(i);
      ASSERT_TRUE(db->Put(WriteOptions{.sync = i % 100 == 99}, key, key).ok());
      expected[key] = key;
    }
    ASSERT_TRUE(db->Checkpoint("/data/checkpoint").ok());
    env_.SimulateCrash();
  }
  // The dead Db is gone; the machine comes back up.
  env_.Reboot();
  std::unique_ptr<Db> copy = Open("/data/checkpoint");
  ASSERT_NE(copy, nullptr);
  EXPECT_EQ(Scan(*copy), expected);
}

// Stops and joins the writer on every exit, including a failed ASSERT, which returns early; a
// joinable std::thread destroyed without join ends the whole test binary.
class BackgroundWriter {
 public:
  explicit BackgroundWriter(Db& db)
      : thread_([&db, this] {
          for (int i = 0; !stop_.load(); ++i) {
            const std::string key = "k" + std::to_string(i % 3000);
            EXPECT_TRUE(db.Put(WriteOptions{}, key, key + "@" + std::to_string(i)).ok());
          }
        }) {}
  BackgroundWriter(const BackgroundWriter&) = delete;
  BackgroundWriter& operator=(const BackgroundWriter&) = delete;
  BackgroundWriter(BackgroundWriter&&) = delete;
  BackgroundWriter& operator=(BackgroundWriter&&) = delete;
  ~BackgroundWriter() {
    stop_.store(true);
    thread_.join();
  }

 private:
  std::atomic<bool> stop_ = false;
  std::thread thread_;
};

TEST_F(SnapshotTest, CheckpointsTakenDuringFlushesAndCompactionsAllOpen) {
  std::unique_ptr<Db> db = Open("/data/db");
  const BackgroundWriter writer(*db);
  for (int n = 0; n < 15; ++n) {
    const std::string dir = "/data/checkpoint" + std::to_string(n);
    ASSERT_TRUE(db->Checkpoint(dir).ok()) << n;
    std::unique_ptr<Db> copy = Open(dir);
    ASSERT_NE(copy, nullptr) << n;
    // Every value is one the writer wrote for that key.
    for (const auto& [key, value] : Scan(*copy)) {
      ASSERT_TRUE(value.starts_with(key + "@")) << key << " " << value;
    }
  }
}

// PosixEnv keeps recent appends in a user-space buffer until a sync, which MemEnv does not
// model, so this runs on real files.
TEST(CheckpointOnDiskTest, IncludesWritesStillInTheLogBuffer) {
  PosixEnv env;
  const std::string root = testing::TempDir() + "osprey_checkpoint_" +
                           std::to_string(std::random_device{}()) + std::to_string(::getpid());
  ASSERT_TRUE(env.CreateDir(root).ok());
  DbOptions options;
  options.env = &env;
  options.create_if_missing = true;
  {
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(options, root + "/db");
    ASSERT_TRUE(db.ok()) << db.status();
    ASSERT_TRUE((*db)->Put(WriteOptions{}, "buffered", "value").ok());
    ASSERT_TRUE((*db)->Checkpoint(root + "/copy").ok());
  }
  options.create_if_missing = false;
  absl::StatusOr<std::unique_ptr<Db>> copy = Db::Open(options, root + "/copy");
  ASSERT_TRUE(copy.ok()) << copy.status();
  const absl::StatusOr<std::string> value = (*copy)->Get(ReadOptions{}, "buffered");
  EXPECT_TRUE(value.ok()) << value.status();
  copy->reset();
  // Leave nothing behind in the shared temporary directory.
  for (const std::string& dir : {root + "/db", root + "/copy"}) {
    absl::StatusOr<std::vector<std::string>> names = env.GetChildren(dir);
    ASSERT_TRUE(names.ok());
    for (const std::string& name : *names) {
      ASSERT_TRUE(env.RemoveFile(std::string(dir).append("/").append(name)).ok());
    }
    ASSERT_EQ(::rmdir(dir.c_str()), 0);
  }
  ASSERT_EQ(::rmdir(root.c_str()), 0);
}

TEST_F(SnapshotTest, ACheckpointRefusesADirectoryThatHoldsADatabase) {
  std::unique_ptr<Db> db = Open("/data/db");
  ASSERT_TRUE(db->Put(WriteOptions{}, "a", "1").ok());
  ASSERT_TRUE(db->Checkpoint("/data/checkpoint").ok());
  EXPECT_EQ(db->Checkpoint("/data/checkpoint").code(), absl::StatusCode::kAlreadyExists);
}

}  // namespace
}  // namespace osprey::store
