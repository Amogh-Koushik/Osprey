#include "osprey/index/shard_builder.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "gtest/gtest.h"
#include "osprey/index/segment_builder.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/segment_writer.h"
#include "osprey/store/env.h"
#include "osprey/store/mem_env.h"
#include "test_corpus.h"

namespace osprey::index {
namespace {

using testing_corpus::Passage;

std::string ReadFile(store::Env& env, const std::string& path) {
  const uint64_t size = *env.GetFileSize(path);
  auto file = env.NewRandomAccessFile(path);
  CHECK(file.ok());
  std::string bytes(size, '\0');
  const absl::StatusOr<std::string_view> read = (*file)->Read(0, size, bytes.data());
  CHECK(read.ok());
  return std::string(*read);
}

std::unique_ptr<ShardBuilder> BuildShard(store::Env& env, const std::string& dir,
                                         const std::vector<Passage>& passages, size_t budget) {
  absl::StatusOr<std::unique_ptr<ShardBuilder>> shard = ShardBuilder::Create(
      env, dir, {.segment_id = "s", .bm25 = {}, .memory_budget_bytes = budget});
  CHECK(shard.ok()) << shard.status();
  for (const Passage& passage : passages) {
    CHECK((*shard)->Add(passage.global_key, passage.title, passage.section, passage.text).ok());
  }
  CHECK((*shard)->FinishDocuments().ok());
  return *std::move(shard);
}

TEST(ShardBuilderTest, ManyRunsProduceTheSameFilesAsOneInMemoryBuild) {
  const std::vector<Passage> passages = testing_corpus::SyntheticPassages(2000, 21);
  store::MemEnv env;
  absl::StatusOr<SegmentBuilder> reference = SegmentBuilder::Create();
  ASSERT_TRUE(reference.ok());
  for (const Passage& passage : passages) {
    reference->Add(passage.global_key, passage.title, passage.section, passage.text);
  }
  ASSERT_TRUE(
      reference->Write(env, "/memory", {.segment_id = "s", .bm25 = {}, .global = nullptr}).ok());

  for (const size_t budget : {size_t{32} << 10, size_t{1} << 20, size_t{1} << 30}) {
    const std::string dir = "/spimi" + std::to_string(budget);
    std::unique_ptr<ShardBuilder> shard = BuildShard(env, dir, passages, budget);
    const GlobalStatistics stats = shard->LocalStatistics("s");
    ASSERT_TRUE(shard->WriteSegment(stats).ok());
    if (budget == size_t{32} << 10) {
      EXPECT_GT(shard->Runs(), 20U);
    }
    for (const std::string_view name : {kMetaFile, kTermsIndexFile, kTermsDictFile, kPostingsFile,
                                        kPositionsFile, kNormsFile, kStoredFile, kDocmapFile}) {
      EXPECT_EQ(ReadFile(env, dir + "/" + std::string(name)),
                ReadFile(env, "/memory/" + std::string(name)))
          << name << " differs with a budget of " << budget;
    }
    const absl::StatusOr<std::vector<std::string>> children = env.GetChildren(dir);
    ASSERT_TRUE(children.ok());
    EXPECT_EQ(children->size(), 8U) << "run files must be removed after the merge";
  }
}

TEST(ShardBuilderTest, StatisticsCountEveryDocumentAcrossRuns) {
  const std::vector<Passage> passages = testing_corpus::SyntheticPassages(500, 22);
  store::MemEnv env;
  std::unique_ptr<ShardBuilder> shard = BuildShard(env, "/s", passages, 16 << 10);
  absl::StatusOr<SegmentBuilder> reference = SegmentBuilder::Create();
  ASSERT_TRUE(reference.ok());
  for (const Passage& passage : passages) {
    reference->Add(passage.global_key, passage.title, passage.section, passage.text);
  }
  const GlobalStatistics expected = reference->LocalStatistics("x");
  const GlobalStatistics actual = shard->LocalStatistics("x");
  EXPECT_EQ(actual.documents, expected.documents);
  EXPECT_EQ(actual.total_lengths, expected.total_lengths);
  EXPECT_EQ(actual.doc_freqs, expected.doc_freqs);
}

}  // namespace
}  // namespace osprey::index
