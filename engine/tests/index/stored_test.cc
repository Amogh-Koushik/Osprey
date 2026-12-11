#include "osprey/index/stored.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/index/block_source.h"
#include "osprey/store/mem_env.h"

namespace osprey::index {
namespace {

class StoredTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(env_.CreateDir("/s").ok()); }

  const BlockSource& Write(const std::string& contents) {
    auto file = env_.NewWritableFile("/s/stored");
    EXPECT_TRUE(file.ok());
    EXPECT_TRUE((*file)->Append(contents).ok());
    EXPECT_TRUE((*file)->Close().ok());
    auto source = PreadSource::Open(env_, "/s/stored");
    EXPECT_TRUE(source.ok());
    source_ = *std::move(source);
    return *source_;
  }

  store::MemEnv env_;
  std::unique_ptr<BlockSource> source_;
};

std::vector<StoredDocument> RandomDocuments(size_t count) {
  std::mt19937_64 random(9);
  std::vector<StoredDocument> documents;
  for (size_t i = 0; i < count; ++i) {
    StoredDocument document{.title = "Title " + std::to_string(i), .text = {}};
    const size_t words = random() % 7 == 0 ? 3000 : 1 + (random() % 150);
    for (size_t word = 0; word < words; ++word) {
      document.text +=
          word % 9 == 0 ? "caf\xc3\xa9 " : "river" + std::to_string(random() % 500) + " ";
    }
    documents.push_back(std::move(document));
  }
  documents[0].text.clear();
  return documents;
}

TEST_F(StoredTest, EveryDocumentReadsBack) {
  const std::vector<StoredDocument> documents = RandomDocuments(700);
  StoredWriter writer;
  for (const StoredDocument& document : documents) {
    writer.Add(document.title, document.text);
  }
  const std::string file = writer.Finish();
  const absl::StatusOr<StoredReader> reader = StoredReader::Open(Write(file));
  ASSERT_TRUE(reader.ok()) << reader.status();
  ASSERT_EQ(reader->Documents(), documents.size());
  for (uint32_t doc = 0; doc < documents.size(); ++doc) {
    const absl::StatusOr<StoredDocument> read = reader->Get(doc);
    ASSERT_TRUE(read.ok()) << read.status();
    ASSERT_EQ(*read, documents[doc]) << doc;
  }
  EXPECT_EQ(reader->Get(700).status().code(), absl::StatusCode::kOutOfRange);
}

TEST_F(StoredTest, BytesTakenEarlyJoinTheRestIntoTheSameFile) {
  const std::vector<StoredDocument> documents = RandomDocuments(300);
  StoredWriter whole;
  StoredWriter streamed;
  std::string pieces;
  for (const StoredDocument& document : documents) {
    whole.Add(document.title, document.text);
    streamed.Add(document.title, document.text);
    pieces += streamed.TakeBytes();
  }
  pieces += streamed.Finish();
  EXPECT_EQ(pieces, whole.Finish());
}

TEST_F(StoredTest, BlocksCompress) {
  const std::vector<StoredDocument> documents = RandomDocuments(700);
  StoredWriter writer;
  size_t raw = 0;
  for (const StoredDocument& document : documents) {
    writer.Add(document.title, document.text);
    raw += document.title.size() + document.text.size();
  }
  EXPECT_LT(writer.Finish().size(), raw / 2);
}

TEST_F(StoredTest, AnEmptyFileHoldsNoDocuments) {
  StoredWriter writer;
  const absl::StatusOr<StoredReader> reader = StoredReader::Open(Write(writer.Finish()));
  ASSERT_TRUE(reader.ok()) << reader.status();
  EXPECT_EQ(reader->Documents(), 0U);
  EXPECT_EQ(reader->Get(0).status().code(), absl::StatusCode::kOutOfRange);
}

TEST_F(StoredTest, AFlippedByteInABlockIsDataLoss) {
  const std::vector<StoredDocument> documents = RandomDocuments(50);
  StoredWriter writer;
  for (const StoredDocument& document : documents) {
    writer.Add(document.title, document.text);
  }
  const std::string file = writer.Finish();
  for (size_t at = 0; at < file.size(); at += 97) {
    std::string damaged = file;
    damaged[at] = static_cast<char>(damaged[at] ^ 0x10);
    const absl::StatusOr<StoredReader> reader = StoredReader::Open(Write(damaged));
    if (!reader.ok()) {
      EXPECT_EQ(reader.status().code(), absl::StatusCode::kDataLoss);
      continue;
    }
    for (uint32_t doc = 0; doc < reader->Documents(); ++doc) {
      const absl::StatusOr<StoredDocument> read = reader->Get(doc);
      if (read.ok()) {
        EXPECT_EQ(*read, documents[doc]) << "a damaged block returned wrong text at " << at;
      } else {
        EXPECT_EQ(read.status().code(), absl::StatusCode::kDataLoss);
      }
    }
  }
}

}  // namespace
}  // namespace osprey::index
