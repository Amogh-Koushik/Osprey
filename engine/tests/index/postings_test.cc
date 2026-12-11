#include "osprey/index/postings.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "osprey/index/bitpack.h"

namespace osprey::index {
namespace {

using testing::ElementsAreArray;

struct List {
  std::vector<uint32_t> doc_ids;
  std::vector<uint32_t> freqs;
  std::vector<uint32_t> positions;
  std::vector<float> scores;
  std::vector<float> block_max;
  float list_max = 0;
};

// Gaps mix runs of consecutive documents with large jumps, as clustered real lists do, and the
// first document is sometimes far from zero so the first block's base is exercised.
List RandomList(std::mt19937_64& random, size_t size) {
  List list;
  auto doc = static_cast<uint32_t>(random() % 3 == 0 ? random() % 1'000'000 : random() % 5);
  for (size_t i = 0; i < size; ++i) {
    list.doc_ids.push_back(doc);
    doc += random() % 4 == 0 ? 1 + static_cast<uint32_t>(random() % 100'000)
                             : 1 + static_cast<uint32_t>(random() % 3);
    const uint32_t freq = random() % 8 == 0 ? 1 + static_cast<uint32_t>(random() % 300)
                                            : 1 + static_cast<uint32_t>(random() % 3);
    list.freqs.push_back(freq);
    std::set<uint32_t> positions;
    while (positions.size() < freq) {
      positions.insert(static_cast<uint32_t>(random() % 5000));
    }
    list.positions.insert(list.positions.end(), positions.begin(), positions.end());
    list.scores.push_back(static_cast<float>(freq) / (static_cast<float>(freq) + 1.2F) *
                          (1.0F + static_cast<float>(random() % 100) / 50.0F));
  }
  for (size_t begin = 0; begin < size; begin += kBlockSize) {
    const size_t end = std::min(begin + kBlockSize, size);
    list.block_max.push_back(*std::max_element(list.scores.begin() + static_cast<ptrdiff_t>(begin),
                                               list.scores.begin() + static_cast<ptrdiff_t>(end)));
  }
  list.list_max = *std::ranges::max_element(list.block_max);
  return list;
}

struct Encoded {
  std::string docs;
  std::string positions;
};

Encoded Encode(const List& list) {
  Encoded encoded;
  AppendPostingsList({.doc_ids = list.doc_ids,
                      .freqs = list.freqs,
                      .positions = list.positions,
                      .block_max_scores = list.block_max,
                      .list_max_score = list.list_max},
                     encoded.docs, encoded.positions);
  return encoded;
}

PostingsCursor Open(const Encoded& encoded, const List& list) {
  return {encoded.docs, encoded.positions, static_cast<uint32_t>(list.doc_ids.size()),
          list.list_max};
}

const std::vector<size_t> kSizes = {1, 2, 127, 128, 129, 255, 256, 257, 1000, 5000};

TEST(PostingsTest, NextVisitsEveryPostingWithItsFrequencyAndPositions) {
  std::mt19937_64 random(1);
  for (const size_t size : kSizes) {
    const List list = RandomList(random, size);
    const Encoded encoded = Encode(list);
    PostingsCursor cursor = Open(encoded, list);
    size_t position = 0;
    for (size_t i = 0; i < size; ++i, cursor.Next()) {
      ASSERT_EQ(cursor.Doc(), list.doc_ids[i]) << "size " << size << " index " << i;
      ASSERT_EQ(cursor.Freq(), list.freqs[i]);
      const std::vector<uint32_t> expected(
          list.positions.begin() + static_cast<ptrdiff_t>(position),
          list.positions.begin() + static_cast<ptrdiff_t>(position + list.freqs[i]));
      ASSERT_THAT(cursor.Positions(), ElementsAreArray(expected));
      position += list.freqs[i];
    }
    EXPECT_EQ(cursor.Doc(), kEndDoc);
    EXPECT_TRUE(cursor.Status().ok()) << cursor.Status();
  }
}

TEST(PostingsTest, NextGeqLandsOnTheFirstDocumentAtOrAfterTheTarget) {
  std::mt19937_64 random(2);
  for (const size_t size : kSizes) {
    const List list = RandomList(random, size);
    const Encoded encoded = Encode(list);
    for (int trial = 0; trial < 20; ++trial) {
      PostingsCursor cursor = Open(encoded, list);
      uint32_t target = 0;
      while (true) {
        target += static_cast<uint32_t>(random() % (trial < 10 ? 50 : 400'000));
        cursor.NextGeq(target);
        const auto expected = std::ranges::lower_bound(list.doc_ids, target);
        if (expected == list.doc_ids.end()) {
          ASSERT_EQ(cursor.Doc(), kEndDoc);
          break;
        }
        ASSERT_EQ(cursor.Doc(), *expected) << "size " << size << " target " << target;
        ASSERT_EQ(cursor.Freq(), list.freqs[static_cast<size_t>(expected - list.doc_ids.begin())]);
      }
      EXPECT_TRUE(cursor.Status().ok()) << cursor.Status();
    }
  }
}

TEST(PostingsTest, NextGeqNeverMovesBackwards) {
  std::mt19937_64 random(3);
  const List list = RandomList(random, 1000);
  const Encoded encoded = Encode(list);
  PostingsCursor cursor = Open(encoded, list);
  cursor.NextGeq(list.doc_ids[500]);
  cursor.NextGeq(list.doc_ids[10]);
  EXPECT_EQ(cursor.Doc(), list.doc_ids[500]);
}

TEST(PostingsTest, ShallowNextGeqReportsTheBlockThatCouldHoldTheTarget) {
  std::mt19937_64 random(4);
  const List list = RandomList(random, 1000);
  const Encoded encoded = Encode(list);
  PostingsCursor cursor = Open(encoded, list);
  for (size_t block = 0; block < list.block_max.size(); ++block) {
    const size_t last = std::min((block + 1) * kBlockSize, list.doc_ids.size()) - 1;
    cursor.ShallowNextGeq(list.doc_ids[last]);
    EXPECT_EQ(cursor.BlockLastDoc(), list.doc_ids[last]);
    EXPECT_GE(cursor.BlockMaxScore(), list.block_max[block]);
    EXPECT_EQ(cursor.Doc(), list.doc_ids[0]) << "a shallow move must not move the document";
  }
  cursor.ShallowNextGeq(list.doc_ids.back() + 1);
  EXPECT_EQ(cursor.BlockLastDoc(), kEndDoc);
  cursor.NextGeq(list.doc_ids[700]);
  EXPECT_EQ(cursor.Doc(), list.doc_ids[700]);
}

TEST(PostingsTest, BlockMaximaAreUpperBoundsWithinOneQuantizationStep) {
  std::mt19937_64 random(5);
  for (int trial = 0; trial < 1000; ++trial) {
    const float list_max = 0.01F + (static_cast<float>(random() % 100'000) / 1000.0F);
    const float block_max = list_max * static_cast<float>(random() % 100'001) / 100'000.0F;
    const float bound = DequantizeBlockMax(QuantizeBlockMax(block_max, list_max), list_max);
    ASSERT_GE(bound, block_max);
    ASSERT_LE(bound, list_max);
    ASSERT_LE(bound - block_max, list_max / 255.0F * 1.001F);
  }
  EXPECT_EQ(DequantizeBlockMax(QuantizeBlockMax(7.5F, 7.5F), 7.5F), 7.5F);
  EXPECT_EQ(QuantizeBlockMax(0, 3.0F), 0);
}

TEST(PostingsTest, TruncatedStreamsEndTheCursorWithDataLoss) {
  std::mt19937_64 random(6);
  const List list = RandomList(random, 300);
  const Encoded encoded = Encode(list);
  for (size_t keep = 0; keep < encoded.docs.size(); keep += 7) {
    PostingsCursor cursor(std::string_view(encoded.docs).substr(0, keep), encoded.positions,
                          static_cast<uint32_t>(list.doc_ids.size()), list.list_max);
    size_t visited = 0;
    while (cursor.Doc() != kEndDoc) {
      ++visited;
      cursor.Next();
    }
    EXPECT_LT(visited, list.doc_ids.size());
    EXPECT_EQ(cursor.Status().code(), absl::StatusCode::kDataLoss) << "kept " << keep;
  }
}

TEST(PostingsTest, AnImpossibleBitWidthIsDataLoss) {
  std::mt19937_64 random(7);
  const List list = RandomList(random, 128);
  Encoded encoded = Encode(list);
  // The header is three varints and a byte; for this list the doc width byte follows at once.
  size_t header = 0;
  for (int varints = 0; varints < 3; ++header) {
    varints += (static_cast<uint8_t>(encoded.docs[header]) & 0x80) == 0 ? 1 : 0;
  }
  encoded.docs[header + 1] = 33;
  const PostingsCursor cursor = Open(encoded, list);
  EXPECT_EQ(cursor.Doc(), kEndDoc);
  EXPECT_EQ(cursor.Status().code(), absl::StatusCode::kDataLoss);
}

TEST(PostingsTest, DamagedPositionsAreDataLoss) {
  std::mt19937_64 random(8);
  const List list = RandomList(random, 200);
  const Encoded encoded = Encode(list);
  PostingsCursor cursor(encoded.docs, std::string_view(encoded.positions).substr(0, 3),
                        static_cast<uint32_t>(list.doc_ids.size()), list.list_max);
  cursor.NextGeq(list.doc_ids[150]);
  EXPECT_TRUE(cursor.Positions().empty());
  EXPECT_EQ(cursor.Status().code(), absl::StatusCode::kDataLoss);
}

TEST(PostingsTest, FullBlocksOfConsecutiveDocumentsWithFrequencyOneAreTiny) {
  List list;
  for (uint32_t doc = 0; doc < 128; ++doc) {
    list.doc_ids.push_back(doc);
    list.freqs.push_back(1);
    list.positions.push_back(0);
  }
  list.block_max = {1.0F};
  list.list_max = 1.0F;
  const Encoded encoded = Encode(list);
  // Header: last doc 127 (1 byte), payload length (1), positions length 128 (2), block maximum
  // (1). Payload: two zero widths and no packed bytes at all.
  EXPECT_EQ(encoded.docs.size(), 7U);
}

}  // namespace
}  // namespace osprey::index
