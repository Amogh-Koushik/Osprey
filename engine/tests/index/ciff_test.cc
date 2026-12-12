#include "osprey/index/ciff.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "ciff/ciff.pb.h"
#include "gtest/gtest.h"
#include "osprey/base/varint.h"
#include "osprey/index/bm25.h"
#include "osprey/index/segment.h"
#include "osprey/index/segment_builder.h"
#include "osprey/store/env.h"
#include "osprey/store/mem_env.h"
#include "osprey/text/analyzer.h"
#include "test_corpus.h"

namespace osprey::index {
namespace {

using testing_corpus::Passage;

// What the CIFF must say, computed from the analyzer alone: term to (doc to tf), and each
// document's text-field length.
struct Expected {
  std::map<std::string, std::map<uint32_t, uint32_t>> postings;
  std::vector<uint32_t> lengths;
};

Expected ExpectedFor(const std::vector<Passage>& passages) {
  absl::StatusOr<text::Analyzer> analyzer = text::Analyzer::Create();
  CHECK(analyzer.ok());
  Expected expected;
  for (uint32_t doc = 0; doc < passages.size(); ++doc) {
    uint32_t length = 0;
    for (const std::string& part :
         {passages[doc].title, passages[doc].section, passages[doc].text}) {
      for (const text::Token& token : analyzer->Analyze(part)) {
        ++expected.postings[token.term][doc];
        ++length;
      }
    }
    expected.lengths.push_back(length);
  }
  return expected;
}

// Splits a CIFF file into its length-delimited messages.
std::vector<std::string_view> Messages(std::string_view file) {
  std::vector<std::string_view> messages;
  while (!file.empty()) {
    const absl::StatusOr<uint64_t> size = ConsumeVarint64(file);
    CHECK(size.ok() && *size <= file.size());
    messages.push_back(file.substr(0, *size));
    file.remove_prefix(*size);
  }
  return messages;
}

class CiffTest : public testing::Test {
 protected:
  // Builds a segment from `passages`, exports it and returns the CIFF bytes.
  std::string Export(const std::vector<Passage>& passages) {
    absl::StatusOr<SegmentBuilder> builder = SegmentBuilder::Create();
    CHECK(builder.ok());
    for (const Passage& passage : passages) {
      builder->Add(passage.global_key, passage.title, passage.section, passage.text);
    }
    CHECK_OK(builder->Write(env_, "/seg", {.segment_id = "s", .bm25 = {}, .global = nullptr}));
    absl::StatusOr<std::unique_ptr<Segment>> segment =
        Segment::Open(env_, "/seg", {.io = IoMode::kPread, .verify_checksums = true});
    CHECK_OK(segment.status());
    absl::StatusOr<std::unique_ptr<store::WritableFile>> out =
        env_.NewWritableFile("/seg/export.ciff");
    CHECK_OK(out.status());
    CHECK_OK(ExportCiff(**segment, "test export", **out));
    CHECK_OK((*out)->Close());
    absl::StatusOr<std::unique_ptr<store::SequentialFile>> in =
        env_.NewSequentialFile("/seg/export.ciff");
    CHECK_OK(in.status());
    std::string file;
    std::string scratch(1 << 16, '\0');
    while (true) {
      absl::StatusOr<std::string_view> chunk = (*in)->Read(scratch.size(), scratch.data());
      CHECK_OK(chunk.status());
      if (chunk->empty()) {
        return file;
      }
      file.append(*chunk);
    }
  }

  store::MemEnv env_;
};

TEST_F(CiffTest, MatchesTheAnalyzedPassages) {
  const std::vector<Passage> passages = testing_corpus::SyntheticPassages(300, 5);
  const Expected expected = ExpectedFor(passages);
  const std::string file = Export(passages);
  const std::vector<std::string_view> messages = Messages(file);
  ASSERT_EQ(messages.size(), 1 + expected.postings.size() + passages.size());

  io::osirrc::ciff::Header header;
  ASSERT_TRUE(header.ParseFromString(std::string(messages[0])));
  uint64_t total_length = 0;
  for (const uint32_t length : expected.lengths) {
    total_length += length;
  }
  EXPECT_EQ(header.version(), kCiffVersion);
  EXPECT_EQ(header.num_postings_lists(), expected.postings.size());
  EXPECT_EQ(header.total_postings_lists(), expected.postings.size());
  EXPECT_EQ(header.num_docs(), passages.size());
  EXPECT_EQ(header.total_docs(), passages.size());
  EXPECT_EQ(header.total_terms_in_collection(), total_length);
  EXPECT_DOUBLE_EQ(header.average_doclength(),
                   static_cast<double>(total_length) / static_cast<double>(passages.size()));
  EXPECT_EQ(header.description(), "test export");

  size_t next = 1;
  for (const auto& [term, docs] : expected.postings) {
    io::osirrc::ciff::PostingsList list;
    ASSERT_TRUE(list.ParseFromString(std::string(messages[next++])));
    ASSERT_EQ(list.term(), term);
    ASSERT_EQ(list.df(), docs.size()) << term;
    ASSERT_EQ(list.postings_size(), docs.size()) << term;
    int64_t cf = 0;
    uint32_t doc = 0;
    int i = 0;
    for (const auto& [expected_doc, tf] : docs) {
      const io::osirrc::ciff::Posting& posting = list.postings(i);
      doc += static_cast<uint32_t>(posting.docid());
      ASSERT_EQ(doc, expected_doc) << term << " posting " << i;
      ASSERT_EQ(posting.tf(), tf) << term << " doc " << doc;
      cf += tf;
      ++i;
    }
    ASSERT_EQ(list.cf(), cf) << term;
  }

  for (uint32_t doc = 0; doc < passages.size(); ++doc) {
    io::osirrc::ciff::DocRecord record;
    ASSERT_TRUE(record.ParseFromString(std::string(messages[next++])));
    EXPECT_EQ(record.docid(), doc);
    EXPECT_EQ(record.collection_docid(), std::to_string(passages[doc].global_key));
    EXPECT_EQ(record.doclength(), DecodeNorm(EncodeNorm(expected.lengths[doc])));
  }
}

TEST_F(CiffTest, AnEmptySegmentHasOnlyAHeader) {
  const std::string file = Export({});
  const std::vector<std::string_view> messages = Messages(file);
  ASSERT_EQ(messages.size(), 1);
  io::osirrc::ciff::Header header;
  ASSERT_TRUE(header.ParseFromString(std::string(messages[0])));
  EXPECT_EQ(header.num_postings_lists(), 0);
  EXPECT_EQ(header.num_docs(), 0);
  EXPECT_EQ(header.average_doclength(), 0.0);
}

}  // namespace
}  // namespace osprey::index
