#include "osprey/index/block_source.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/env.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/posix_env.h"

namespace osprey::index {
namespace {

std::string Contents() {
  std::string contents;
  for (int i = 0; i < 10'000; ++i) {
    contents.push_back(static_cast<char>(i * 7 % 251));
  }
  return contents;
}

void WriteFile(store::Env& env, const std::string& path, const std::string& contents) {
  auto file = env.NewWritableFile(path);
  ASSERT_TRUE(file.ok()) << file.status();
  ASSERT_TRUE((*file)->Append(contents).ok());
  ASSERT_TRUE((*file)->Close().ok());
}

void ExpectReadsMatch(const BlockSource& source, const std::string& contents) {
  EXPECT_EQ(source.Size(), contents.size());
  std::string scratch;
  for (const auto& [offset, n] : std::vector<std::pair<uint64_t, size_t>>{
           {0, 0}, {0, 1}, {17, 4096}, {9'999, 1}, {0, 10'000}, {10'000, 0}}) {
    const absl::StatusOr<std::string_view> read = source.Read(offset, n, scratch);
    ASSERT_TRUE(read.ok()) << read.status();
    EXPECT_EQ(*read, std::string_view(contents).substr(offset, n));
  }
  for (const auto& [offset, n] : std::vector<std::pair<uint64_t, size_t>>{
           {9'999, 2}, {10'001, 0}, {0, 10'001}, {UINT64_MAX, 2}}) {
    EXPECT_EQ(source.Read(offset, n, scratch).status().code(), absl::StatusCode::kDataLoss)
        << offset << " " << n;
  }
}

TEST(BlockSourceTest, PreadSourceReadsFromAnyEnv) {
  store::MemEnv env;
  ASSERT_TRUE(env.CreateDir("/segment").ok());
  const std::string contents = Contents();
  WriteFile(env, "/segment/postings.doc", contents);
  const auto source = PreadSource::Open(env, "/segment/postings.doc");
  ASSERT_TRUE(source.ok()) << source.status();
  ExpectReadsMatch(**source, contents);
}

TEST(BlockSourceTest, MmapSourceMapsARealFile) {
  store::PosixEnv env;
  const std::string path = testing::TempDir() + "/block_source_mmap";
  const std::string contents = Contents();
  WriteFile(env, path, contents);
  const auto source = MmapSource::Open(path);
  ASSERT_TRUE(source.ok()) << source.status();
  ExpectReadsMatch(**source, contents);
  const std::string scratch;
  EXPECT_TRUE(scratch.empty()) << "mapped reads do not copy";
}

TEST(BlockSourceTest, MmapSourceMapsAnEmptyFile) {
  store::PosixEnv env;
  const std::string path = testing::TempDir() + "/block_source_empty";
  WriteFile(env, path, "");
  const auto source = MmapSource::Open(path);
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ((*source)->Size(), 0U);
}

TEST(BlockSourceTest, OpeningAMissingFileFails) {
  store::MemEnv env;
  EXPECT_FALSE(PreadSource::Open(env, "/missing").ok());
  EXPECT_FALSE(MmapSource::Open(testing::TempDir() + "/no_such_file").ok());
}

}  // namespace
}  // namespace osprey::index
