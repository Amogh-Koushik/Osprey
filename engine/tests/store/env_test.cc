#include "osprey/store/env.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/posix_env.h"

namespace osprey::store {
namespace {

using ::testing::UnorderedElementsAre;

std::string ReadAll(Env& env, const std::string& path) {
  absl::StatusOr<std::unique_ptr<SequentialFile>> file = env.NewSequentialFile(path);
  EXPECT_TRUE(file.ok()) << file.status();
  std::string contents;
  std::array<char, 7> scratch{};
  while (true) {
    absl::StatusOr<std::string_view> chunk = (*file)->Read(scratch.size(), scratch.data());
    EXPECT_TRUE(chunk.ok()) << chunk.status();
    if (chunk->empty()) {
      return contents;
    }
    contents.append(*chunk);
  }
}

void WriteFile(Env& env, const std::string& path, std::string_view data) {
  absl::StatusOr<std::unique_ptr<WritableFile>> file = env.NewWritableFile(path);
  ASSERT_TRUE(file.ok()) << file.status();
  ASSERT_TRUE((*file)->Append(data).ok());
  ASSERT_TRUE((*file)->Sync().ok());
  ASSERT_TRUE((*file)->Close().ok());
}

struct EnvCase {
  std::string name;
  std::function<std::unique_ptr<Env>()> make;
};

class EnvContractTest : public testing::TestWithParam<EnvCase> {
 protected:
  void SetUp() override {
    env_ = GetParam().make();
    dir_ = "/db";
    if (GetParam().name == "posix") {
      // ctest runs each test in its own process, so a directory named after the test is private.
      // A parameterized test's name contains '/', which must not become a nested directory.
      std::string name = testing::UnitTest::GetInstance()->current_test_info()->name();
      std::ranges::replace(name, '/', '_');
      dir_ = testing::TempDir() + "/osprey-env-" + name;
      std::error_code ignored;
      std::filesystem::remove_all(dir_, ignored);
    }
    ASSERT_TRUE(env_->CreateDir(dir_).ok());
  }

  std::unique_ptr<Env> env_;
  std::string dir_;
};

TEST_P(EnvContractTest, WritesAndReadsBackAFileSequentially) {
  WriteFile(*env_, dir_ + "/a", "hello world, this is longer than the scratch buffer");
  EXPECT_EQ(ReadAll(*env_, dir_ + "/a"), "hello world, this is longer than the scratch buffer");
  EXPECT_EQ(*env_->GetFileSize(dir_ + "/a"), 51U);
}

TEST_P(EnvContractTest, ReadsAtRandomOffsetsAndReturnsFewerBytesAtTheEnd) {
  WriteFile(*env_, dir_ + "/a", "0123456789");
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = env_->NewRandomAccessFile(dir_ + "/a");
  ASSERT_TRUE(file.ok()) << file.status();
  std::array<char, 16> scratch{};
  EXPECT_EQ(*(*file)->Read(3, 4, scratch.data()), "3456");
  EXPECT_EQ(*(*file)->Read(8, 10, scratch.data()), "89");
  EXPECT_EQ(*(*file)->Read(12, 3, scratch.data()), "");
}

TEST_P(EnvContractTest, AppendableFilesKeepExistingContents) {
  WriteFile(*env_, dir_ + "/a", "abc");
  absl::StatusOr<std::unique_ptr<WritableFile>> file = env_->NewAppendableFile(dir_ + "/a");
  ASSERT_TRUE(file.ok());
  ASSERT_TRUE((*file)->Append("def").ok());
  ASSERT_TRUE((*file)->Close().ok());
  EXPECT_EQ(ReadAll(*env_, dir_ + "/a"), "abcdef");
}

TEST_P(EnvContractTest, NewWritableFileTruncatesAnExistingFile) {
  WriteFile(*env_, dir_ + "/a", "long old contents");
  WriteFile(*env_, dir_ + "/a", "new");
  EXPECT_EQ(ReadAll(*env_, dir_ + "/a"), "new");
}

TEST_P(EnvContractTest, ListsRenamesLinksTruncatesAndRemoves) {
  WriteFile(*env_, dir_ + "/a", "aaaa");
  WriteFile(*env_, dir_ + "/b", "bb");
  ASSERT_TRUE(env_->RenameFile(dir_ + "/b", dir_ + "/c").ok());
  ASSERT_TRUE(env_->LinkFile(dir_ + "/a", dir_ + "/d").ok());
  ASSERT_TRUE(env_->TruncateFile(dir_ + "/a", 2).ok());
  EXPECT_THAT(*env_->GetChildren(dir_), UnorderedElementsAre("a", "c", "d"));
  EXPECT_EQ(ReadAll(*env_, dir_ + "/c"), "bb");
  EXPECT_EQ(ReadAll(*env_, dir_ + "/a"), "aa");
  ASSERT_TRUE(env_->RemoveFile(dir_ + "/c").ok());
  EXPECT_FALSE(env_->FileExists(dir_ + "/c"));
  EXPECT_TRUE(env_->FileExists(dir_ + "/a"));
}

TEST_P(EnvContractTest, RenameReplacesTheDestination) {
  WriteFile(*env_, dir_ + "/a", "new");
  WriteFile(*env_, dir_ + "/b", "old");
  ASSERT_TRUE(env_->RenameFile(dir_ + "/a", dir_ + "/b").ok());
  EXPECT_EQ(ReadAll(*env_, dir_ + "/b"), "new");
  EXPECT_FALSE(env_->FileExists(dir_ + "/a"));
}

TEST_P(EnvContractTest, MissingFilesAreNotFound) {
  EXPECT_EQ(env_->NewSequentialFile(dir_ + "/missing").status().code(),
            absl::StatusCode::kNotFound);
  EXPECT_EQ(env_->NewRandomAccessFile(dir_ + "/missing").status().code(),
            absl::StatusCode::kNotFound);
  EXPECT_EQ(env_->GetFileSize(dir_ + "/missing").status().code(), absl::StatusCode::kNotFound);
  EXPECT_EQ(env_->RemoveFile(dir_ + "/missing").code(), absl::StatusCode::kNotFound);
}

TEST_P(EnvContractTest, ALockFileCanBeHeldOnlyOnceUntilReleased) {
  absl::StatusOr<std::unique_ptr<FileLock>> first = env_->LockFile(dir_ + "/LOCK");
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(env_->LockFile(dir_ + "/LOCK").status().code(), absl::StatusCode::kUnavailable);
  first->reset();
  EXPECT_TRUE(env_->LockFile(dir_ + "/LOCK").ok());
}

INSTANTIATE_TEST_SUITE_P(
    AllEnvs, EnvContractTest,
    testing::Values(EnvCase{"posix", [] { return std::make_unique<PosixEnv>(); }},
                    EnvCase{"mem", [] { return std::make_unique<MemEnv>(); }}),
    [](const testing::TestParamInfo<EnvCase>& info) { return info.param.name; });

}  // namespace
}  // namespace osprey::store
