#include "osprey/store/version_set.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/fault_injection_env.h"
#include "osprey/store/filename.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

std::string Key(std::string_view user_key, SequenceNumber sequence) {
  std::string out;
  AppendInternalKey(user_key, sequence, ValueType::kValue, out);
  return out;
}

FileMetaData File(uint64_t number, std::string_view smallest, std::string_view largest) {
  return {.number = number,
          .size = 1000 * number,
          .smallest = Key(smallest, 1),
          .largest = Key(largest, 1)};
}

TEST(FileNameTest, ParsesTheNamesItProduces) {
  EXPECT_EQ(ParseFileName("000012.log"), (ParsedFileName{.type = FileType::kLog, .number = 12}));
  EXPECT_EQ(ParseFileName("000005.sst"), (ParsedFileName{.type = FileType::kTable, .number = 5}));
  EXPECT_EQ(ParseFileName("MANIFEST-000003"),
            (ParsedFileName{.type = FileType::kManifest, .number = 3}));
  EXPECT_EQ(ParseFileName("CURRENT"), (ParsedFileName{.type = FileType::kCurrent, .number = 0}));
  EXPECT_EQ(ParseFileName("LOCK"), (ParsedFileName{.type = FileType::kLock, .number = 0}));
  EXPECT_EQ(ParseFileName("notes.txt"), std::nullopt);
  EXPECT_EQ(ParseFileName("12x.sst"), std::nullopt);
  EXPECT_EQ(TableFileName("/db", 7), "/db/000007.sst");
}

class VersionSetTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(base_.CreateDir("/db").ok()); }

  MemEnv base_;
  FaultInjectionEnv env_{&base_};
};

TEST_F(VersionSetTest, ANewDatabaseStartsEmptyAndRecoversItsEdits) {
  {
    VersionSet versions("/db", &env_);
    ASSERT_TRUE(versions.Recover(/*create_if_missing=*/true).ok());
    EXPECT_EQ(versions.Current()->NumFiles(0), 0);
    VersionEdit edit;
    edit.new_files.emplace_back(0, File(versions.NewFileNumber(), "a", "m"));
    edit.new_files.emplace_back(1, File(versions.NewFileNumber(), "c", "z"));
    edit.last_sequence = 42;
    ASSERT_TRUE(versions.LogAndApply(edit).ok());
    VersionEdit removal;
    removal.deleted_files.emplace(0, edit.new_files[0].second.number);
    ASSERT_TRUE(versions.LogAndApply(removal).ok());
  }
  VersionSet reopened("/db", &env_);
  ASSERT_TRUE(reopened.Recover(/*create_if_missing=*/false).ok());
  EXPECT_EQ(reopened.Current()->NumFiles(0), 0);
  ASSERT_EQ(reopened.Current()->NumFiles(1), 1);
  EXPECT_EQ(reopened.Current()->Files(1)[0].smallest, Key("c", 1));
  EXPECT_EQ(reopened.LastSequence(), 42U);
  // File numbers already handed out are never reused after a restart.
  EXPECT_GT(reopened.NewFileNumber(), 3U);
}

TEST_F(VersionSetTest, OpeningAMissingDatabaseWithoutCreateIsNotFound) {
  VersionSet versions("/db", &env_);
  EXPECT_EQ(versions.Recover(/*create_if_missing=*/false).code(), absl::StatusCode::kNotFound);
}

TEST_F(VersionSetTest, EveryAcknowledgedEditSurvivesACrash) {
  std::set<uint64_t> acknowledged;
  {
    VersionSet versions("/db", &env_);
    ASSERT_TRUE(versions.Recover(true).ok());
    for (int i = 0; i < 20; ++i) {
      VersionEdit edit;
      const uint64_t number = versions.NewFileNumber();
      edit.new_files.emplace_back(
          1, File(number, "k" + std::to_string(100 + i), "k" + std::to_string(100 + i) + "z"));
      ASSERT_TRUE(versions.LogAndApply(edit).ok());
      acknowledged.insert(number);
    }
  }
  env_.SimulateCrash();
  VersionSet recovered("/db", &env_);
  ASSERT_TRUE(recovered.Recover(false).ok());
  std::set<uint64_t> present;
  for (const FileMetaData& file : recovered.Current()->Files(1)) {
    present.insert(file.number);
  }
  EXPECT_EQ(present, acknowledged);
}

TEST_F(VersionSetTest, ADamagedEditInTheMiddleOfTheManifestFailsRecovery) {
  uint64_t manifest = 0;
  {
    VersionSet versions("/db", &env_);
    ASSERT_TRUE(versions.Recover(true).ok());
    for (int i = 0; i < 5; ++i) {
      VersionEdit edit;
      edit.new_files.emplace_back(1, File(versions.NewFileNumber(), "k" + std::to_string(i),
                                          "k" + std::to_string(i) + "z"));
      ASSERT_TRUE(versions.LogAndApply(edit).ok());
    }
    manifest = versions.ManifestNumber();
  }
  // Flip a byte a third of the way in: inside an early edit, with complete edits after it.
  const std::string path = ManifestFileName("/db", manifest);
  const uint64_t size = *base_.GetFileSize(path);
  std::string bytes(size, '\0');
  bytes = std::string(*(*base_.NewRandomAccessFile(path))->Read(0, size, bytes.data()));
  bytes[size / 3] ^= 0x10;
  ASSERT_TRUE((*base_.NewWritableFile(path))->Append(bytes).ok());
  VersionSet recovered("/db", &env_);
  EXPECT_EQ(recovered.Recover(false).code(), absl::StatusCode::kDataLoss);
}

TEST_F(VersionSetTest, LiveFilesIncludeThoseOfOlderVersionsStillInUse) {
  VersionSet versions("/db", &env_);
  ASSERT_TRUE(versions.Recover(true).ok());
  VersionEdit add;
  add.new_files.emplace_back(0, File(10, "a", "b"));
  ASSERT_TRUE(versions.LogAndApply(add).ok());
  const std::shared_ptr<const Version> held = versions.Current();
  VersionEdit remove;
  remove.deleted_files.emplace(0, 10);
  ASSERT_TRUE(versions.LogAndApply(remove).ok());
  EXPECT_TRUE(versions.LiveFiles().contains(10));
  EXPECT_EQ(held->NumFiles(0), 1);
}

TEST_F(VersionSetTest, AFileIsNoLongerLiveOnceNoVersionNamesIt) {
  VersionSet versions("/db", &env_);
  ASSERT_TRUE(versions.Recover(true).ok());
  VersionEdit add;
  add.new_files.emplace_back(0, File(10, "a", "b"));
  ASSERT_TRUE(versions.LogAndApply(add).ok());
  VersionEdit remove;
  remove.deleted_files.emplace(0, 10);
  ASSERT_TRUE(versions.LogAndApply(remove).ok());
  EXPECT_FALSE(versions.LiveFiles().contains(10));
}

TEST_F(VersionSetTest, LevelsAboveZeroStaySortedByKey) {
  VersionSet versions("/db", &env_);
  ASSERT_TRUE(versions.Recover(true).ok());
  VersionEdit edit;
  edit.new_files.emplace_back(2, File(21, "m", "p"));
  edit.new_files.emplace_back(2, File(22, "a", "c"));
  edit.new_files.emplace_back(2, File(23, "x", "z"));
  ASSERT_TRUE(versions.LogAndApply(edit).ok());
  const std::vector<FileMetaData>& files = versions.Current()->Files(2);
  ASSERT_EQ(files.size(), 3U);
  EXPECT_EQ(files[0].number, 22U);
  EXPECT_EQ(files[1].number, 21U);
  EXPECT_EQ(files[2].number, 23U);
}

}  // namespace
}  // namespace osprey::store
