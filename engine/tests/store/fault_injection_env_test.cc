#include "osprey/store/fault_injection_env.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/env.h"
#include "osprey/store/mem_env.h"

namespace osprey::store {
namespace {

class FaultInjectionEnvTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(env_.CreateDir("/db").ok()); }

  std::unique_ptr<WritableFile> Create(const std::string& path) {
    absl::StatusOr<std::unique_ptr<WritableFile>> file = env_.NewWritableFile(path);
    EXPECT_TRUE(file.ok()) << file.status();
    return *std::move(file);
  }

  std::string Contents(const std::string& path) {
    absl::StatusOr<uint64_t> size = base_.GetFileSize(path);
    EXPECT_TRUE(size.ok()) << size.status();
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = base_.NewRandomAccessFile(path);
    std::string scratch(*size, '\0');
    return std::string(*(*file)->Read(0, *size, scratch.data()));
  }

  MemEnv base_;
  FaultInjectionEnv env_{&base_};
};

TEST_F(FaultInjectionEnvTest, KeepsSyncedBytesAndDropsTheUnsyncedTail) {
  std::unique_ptr<WritableFile> file = Create("/db/log");
  ASSERT_TRUE(env_.SyncDir("/db").ok());
  ASSERT_TRUE(file->Append("synced").ok());
  ASSERT_TRUE(file->Sync().ok());
  ASSERT_TRUE(file->Append(" lost").ok());
  env_.SimulateCrash();
  EXPECT_EQ(Contents("/db/log"), "synced");
}

TEST_F(FaultInjectionEnvTest, AFileWhoseDirectoryWasNeverSyncedDisappears) {
  std::unique_ptr<WritableFile> file = Create("/db/new");
  ASSERT_TRUE(file->Append("data").ok());
  ASSERT_TRUE(file->Sync().ok());
  env_.SimulateCrash();
  EXPECT_FALSE(base_.FileExists("/db/new"));
}

TEST_F(FaultInjectionEnvTest, AnUnsyncedRenameIsUndoneAndRestoresTheOldDestination) {
  std::unique_ptr<WritableFile> current = Create("/db/CURRENT");
  ASSERT_TRUE(current->Append("MANIFEST-1").ok());
  ASSERT_TRUE(current->Sync().ok());
  ASSERT_TRUE(env_.SyncDir("/db").ok());
  std::unique_ptr<WritableFile> next = Create("/db/CURRENT.tmp");
  ASSERT_TRUE(next->Append("MANIFEST-2").ok());
  ASSERT_TRUE(next->Sync().ok());
  ASSERT_TRUE(env_.RenameFile("/db/CURRENT.tmp", "/db/CURRENT").ok());
  env_.SimulateCrash();
  EXPECT_EQ(Contents("/db/CURRENT"), "MANIFEST-1");
  EXPECT_FALSE(base_.FileExists("/db/CURRENT.tmp"));
}

TEST_F(FaultInjectionEnvTest, ARenameFollowedByADirectorySyncSurvives) {
  std::unique_ptr<WritableFile> next = Create("/db/CURRENT.tmp");
  ASSERT_TRUE(next->Append("MANIFEST-2").ok());
  ASSERT_TRUE(next->Sync().ok());
  ASSERT_TRUE(env_.RenameFile("/db/CURRENT.tmp", "/db/CURRENT").ok());
  ASSERT_TRUE(env_.SyncDir("/db").ok());
  env_.SimulateCrash();
  EXPECT_EQ(Contents("/db/CURRENT"), "MANIFEST-2");
}

TEST_F(FaultInjectionEnvTest, AnUnsyncedRemovalIsUndone) {
  std::unique_ptr<WritableFile> file = Create("/db/table");
  ASSERT_TRUE(file->Append("rows").ok());
  ASSERT_TRUE(file->Sync().ok());
  ASSERT_TRUE(env_.SyncDir("/db").ok());
  ASSERT_TRUE(env_.RemoveFile("/db/table").ok());
  env_.SimulateCrash();
  EXPECT_EQ(Contents("/db/table"), "rows");
}

TEST_F(FaultInjectionEnvTest, FilesOpenBeforeACrashRejectFurtherWrites) {
  std::unique_ptr<WritableFile> file = Create("/db/log");
  env_.SimulateCrash();
  EXPECT_FALSE(file->Append("after").ok());
  EXPECT_FALSE(file->Sync().ok());
}

TEST_F(FaultInjectionEnvTest, NothingChangesOnDiskBetweenACrashAndTheReboot) {
  std::unique_ptr<WritableFile> file = Create("/db/kept");
  ASSERT_TRUE(file->Sync().ok());
  ASSERT_TRUE(env_.SyncDir("/db").ok());
  env_.SimulateCrash();
  EXPECT_EQ(env_.NewWritableFile("/db/new").status().code(), absl::StatusCode::kUnavailable);
  EXPECT_EQ(env_.RemoveFile("/db/kept").code(), absl::StatusCode::kUnavailable);
  EXPECT_EQ(env_.RenameFile("/db/kept", "/db/moved").code(), absl::StatusCode::kUnavailable);
  EXPECT_EQ(env_.SyncDir("/db").code(), absl::StatusCode::kUnavailable);
  EXPECT_TRUE(env_.FileExists("/db/kept"));
  env_.Reboot();
  EXPECT_TRUE(env_.NewWritableFile("/db/new").ok());
  EXPECT_TRUE(env_.RemoveFile("/db/kept").ok());
}

}  // namespace
}  // namespace osprey::store
