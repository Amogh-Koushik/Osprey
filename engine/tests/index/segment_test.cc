#include "osprey/index/segment.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "osprey/index/bm25.h"
#include "osprey/index/dictionary.h"
#include "osprey/index/postings.h"
#include "osprey/index/segment_builder.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/segment_writer.h"
#include "osprey/index/stored.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/posix_env.h"
#include "osprey/text/analyzer.h"
#include "test_corpus.h"

namespace osprey::index {
namespace {

using testing::ElementsAreArray;
using testing_corpus::Passage;

// Doc id to positions, per term, built from the analyzer directly: an independent account of
// what the segment must contain.
using Postings = std::map<uint32_t, std::vector<uint32_t>>;

struct Oracle {
  std::array<std::map<std::string, Postings>, kFieldCount> fields;
  std::array<std::vector<uint32_t>, kFieldCount> lengths;
};

Oracle BuildOracle(const std::vector<Passage>& passages) {
  absl::StatusOr<text::Analyzer> analyzer = text::Analyzer::Create();
  CHECK(analyzer.ok());
  Oracle oracle;
  for (uint32_t doc = 0; doc < passages.size(); ++doc) {
    const Passage& passage = passages[doc];
    uint32_t next = 0;
    uint32_t length = 0;
    for (const std::string& part : {passage.title, passage.section, passage.text}) {
      const std::vector<text::Token> tokens = analyzer->Analyze(part);
      for (const text::Token& token : tokens) {
        oracle.fields[0][token.term][doc].push_back(next + token.position);
      }
      if (!tokens.empty()) {
        next += tokens.back().position + 2;
      }
      length += static_cast<uint32_t>(tokens.size());
    }
    oracle.lengths[0].push_back(length);
    const std::vector<text::Token> title = analyzer->Analyze(passage.title);
    for (const text::Token& token : title) {
      oracle.fields[1][token.term][doc].push_back(token.position);
    }
    oracle.lengths[1].push_back(static_cast<uint32_t>(title.size()));
  }
  return oracle;
}

SegmentBuildOptions BuildOptions(std::string id, const GlobalStatistics* global = nullptr) {
  return {.segment_id = std::move(id), .bm25 = {}, .global = global};
}

SegmentBuilder Build(const std::vector<Passage>& passages) {
  absl::StatusOr<SegmentBuilder> builder = SegmentBuilder::Create();
  CHECK(builder.ok());
  for (const Passage& passage : passages) {
    builder->Add(passage.global_key, passage.title, passage.section, passage.text);
  }
  return *std::move(builder);
}

void ExpectSegmentMatchesOracle(const Segment& segment, const std::vector<Passage>& passages,
                                const Oracle& oracle) {
  ASSERT_EQ(segment.Documents(), passages.size());
  for (int f = 0; f < kFieldCount; ++f) {
    const auto field = static_cast<Field>(f);
    const std::span<const uint8_t> norms = segment.Norms(field);
    ASSERT_EQ(norms.size(), passages.size());
    for (uint32_t doc = 0; doc < passages.size(); ++doc) {
      ASSERT_EQ(norms[doc], EncodeNorm(oracle.lengths[f][doc]));
    }
    for (const auto& [term, postings] : oracle.fields[f]) {
      const absl::StatusOr<std::optional<TermInfo>> info = segment.FindTerm(field, term);
      ASSERT_TRUE(info.ok()) << info.status();
      ASSERT_TRUE(info->has_value()) << term;
      const TermInfo term_info = info->value_or(TermInfo{});
      ASSERT_EQ(term_info.doc_freq, postings.size()) << term;
      absl::StatusOr<std::unique_ptr<TermPostings>> opened = segment.OpenPostings(term_info, true);
      ASSERT_TRUE(opened.ok()) << opened.status();
      PostingsCursor& cursor = (*opened)->Cursor();
      const TermScorer scorer = segment.Bm25For(field).ForTerm(term_info.global_doc_freq);
      float list_max = 0;
      for (const auto& [doc, positions] : postings) {
        ASSERT_EQ(cursor.Doc(), doc) << term;
        ASSERT_EQ(cursor.Freq(), positions.size());
        ASSERT_THAT(cursor.Positions(), ElementsAreArray(positions));
        const float score = scorer.Score(cursor.Freq(), norms[doc]);
        cursor.ShallowNextGeq(doc);
        ASSERT_GE(cursor.BlockMaxScore(), score) << term << " doc " << doc;
        list_max = std::max(list_max, score);
        cursor.Next();
      }
      ASSERT_EQ(cursor.Doc(), kEndDoc);
      ASSERT_TRUE(cursor.Status().ok()) << cursor.Status();
      ASSERT_EQ(term_info.max_score, list_max) << term;
    }
  }
  for (uint32_t doc = 0; doc < passages.size(); doc += 37) {
    EXPECT_EQ(segment.GlobalKey(doc), passages[doc].global_key);
    const absl::StatusOr<StoredDocument> stored = segment.Stored(doc);
    ASSERT_TRUE(stored.ok()) << stored.status();
    EXPECT_EQ(stored->title, passages[doc].title);
    EXPECT_EQ(stored->text, passages[doc].text);
  }
  const absl::StatusOr<std::optional<TermInfo>> absent = segment.FindTerm(Field::kText, "zzzzq");
  ASSERT_TRUE(absent.ok());
  EXPECT_FALSE(absent->has_value());
}

class SegmentTest : public testing::Test {
 protected:
  void SetUp() override {
    passages_ = testing_corpus::SyntheticPassages(1500, 11);
    oracle_ = BuildOracle(passages_);
  }

  std::vector<Passage> passages_;
  Oracle oracle_;
};

TEST_F(SegmentTest, PreadSegmentHoldsExactlyWhatTheAnalyzerProduced) {
  store::MemEnv env;
  const SegmentBuilder builder = Build(passages_);
  ASSERT_TRUE(builder.Write(env, "/seg", BuildOptions("s0")).ok());
  const absl::StatusOr<std::unique_ptr<Segment>> segment =
      Segment::Open(env, "/seg", {.io = IoMode::kPread, .verify_checksums = true});
  ASSERT_TRUE(segment.ok()) << segment.status();
  ExpectSegmentMatchesOracle(**segment, passages_, oracle_);
  EXPECT_EQ((*segment)->Meta().segment_id(), "s0");
  EXPECT_EQ((*segment)->Meta().analyzer_version(), text::kAnalyzerVersion);
}

TEST_F(SegmentTest, MmapSegmentReadsTheSame) {
  store::PosixEnv env;
  const std::string dir = testing::TempDir() + "/segment_mmap_" + std::to_string(getpid());
  const SegmentBuilder builder = Build(passages_);
  ASSERT_TRUE(builder.Write(env, dir, BuildOptions("s0")).ok());
  const absl::StatusOr<std::unique_ptr<Segment>> segment =
      Segment::Open(env, dir, {.io = IoMode::kMmap, .verify_checksums = true});
  ASSERT_TRUE(segment.ok()) << segment.status();
  ExpectSegmentMatchesOracle(**segment, passages_, oracle_);
}

TEST_F(SegmentTest, GlobalStatisticsDecideIdfAcrossShards) {
  const std::vector<Passage> first(passages_.begin(), passages_.begin() + 700);
  const std::vector<Passage> second(passages_.begin() + 700, passages_.end());
  const SegmentBuilder shard0 = Build(first);
  const SegmentBuilder shard1 = Build(second);
  const std::vector<GlobalStatistics> shards = {shard0.LocalStatistics("a"),
                                                shard1.LocalStatistics("b")};
  const GlobalStatistics global = MergeStatistics("v1", shards);
  EXPECT_EQ(global.documents, passages_.size());
  store::MemEnv env;
  ASSERT_TRUE(shard0.Write(env, "/shard0", BuildOptions("s0", &global)).ok());
  const absl::StatusOr<std::unique_ptr<Segment>> segment =
      Segment::Open(env, "/shard0", {.io = IoMode::kPread, .verify_checksums = true});
  ASSERT_TRUE(segment.ok()) << segment.status();
  EXPECT_EQ((*segment)->Meta().global_stats_id(), "v1");
  EXPECT_EQ((*segment)->Meta().global_document_count(), passages_.size());
  EXPECT_EQ((*segment)->Documents(), 700U);
  // Every term's global df is the whole collection's, which the full oracle counts.
  ASSERT_TRUE((*segment)
                  ->ForEachTerm([&](Field field, std::string_view term, const TermInfo& info) {
                    const auto& postings =
                        oracle_.fields[static_cast<size_t>(field)].at(std::string(term));
                    EXPECT_EQ(info.global_doc_freq, postings.size()) << term;
                    EXPECT_LE(info.doc_freq, info.global_doc_freq);
                    return true;
                  })
                  .ok());
}

TEST_F(SegmentTest, ADamagedFileFailsItsChecksum) {
  store::MemEnv env;
  ASSERT_TRUE(Build(passages_).Write(env, "/seg", BuildOptions("s0")).ok());
  auto file = env.NewRandomAccessFile("/seg/postings.doc");
  ASSERT_TRUE(file.ok());
  const uint64_t size = *env.GetFileSize("/seg/postings.doc");
  std::string bytes(size, '\0');
  ASSERT_TRUE((*file)->Read(0, size, bytes.data()).ok());
  bytes[size / 2] = static_cast<char>(bytes[size / 2] ^ 1);
  auto rewritten = env.NewWritableFile("/seg/postings.doc");
  ASSERT_TRUE(rewritten.ok());
  ASSERT_TRUE((*rewritten)->Append(bytes).ok());
  ASSERT_TRUE((*rewritten)->Close().ok());
  EXPECT_EQ(
      Segment::Open(env, "/seg", {.io = IoMode::kPread, .verify_checksums = true}).status().code(),
      absl::StatusCode::kDataLoss);
  EXPECT_TRUE(Segment::Open(env, "/seg", {.io = IoMode::kPread, .verify_checksums = false}).ok());
}

TEST_F(SegmentTest, ASegmentFromAnotherAnalyzerVersionIsRefused) {
  store::MemEnv env;
  ASSERT_TRUE(Build(passages_).Write(env, "/seg", BuildOptions("s0")).ok());
  const uint64_t size = *env.GetFileSize("/seg/meta.pb");
  auto file = env.NewRandomAccessFile("/seg/meta.pb");
  std::string bytes(size, '\0');
  ASSERT_TRUE((*file)->Read(0, size, bytes.data()).ok());
  v1::SegmentMeta meta;
  ASSERT_TRUE(meta.ParseFromString(bytes));
  meta.set_analyzer_version(text::kAnalyzerVersion + 1);
  auto rewritten = env.NewWritableFile("/seg/meta.pb");
  ASSERT_TRUE((*rewritten)->Append(meta.SerializeAsString()).ok());
  ASSERT_TRUE((*rewritten)->Close().ok());
  EXPECT_EQ(
      Segment::Open(env, "/seg", {.io = IoMode::kPread, .verify_checksums = true}).status().code(),
      absl::StatusCode::kFailedPrecondition);
}

TEST_F(SegmentTest, AMissingFileIsReported) {
  store::MemEnv env;
  ASSERT_TRUE(Build(passages_).Write(env, "/seg", BuildOptions("s0")).ok());
  ASSERT_TRUE(env.RemoveFile("/seg/norms").ok());
  EXPECT_FALSE(Segment::Open(env, "/seg", {.io = IoMode::kPread, .verify_checksums = true}).ok());
}

TEST_F(SegmentTest, WritingIntoAnExistingSegmentDirectoryFails) {
  store::MemEnv env;
  const SegmentBuilder builder = Build(passages_);
  ASSERT_TRUE(builder.Write(env, "/seg", BuildOptions("s0")).ok());
  EXPECT_EQ(builder.Write(env, "/seg", BuildOptions("s0")).code(),
            absl::StatusCode::kAlreadyExists);
}

}  // namespace
}  // namespace osprey::index
