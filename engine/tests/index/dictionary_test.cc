#include "osprey/index/dictionary.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"

namespace osprey::index {
namespace {

using Terms = std::map<std::string, TermInfo>;

// Terms share prefixes the way stems of one root do ("rail", "railway", "railways"), and
// include bytes above 0x7f, so the comparison must be bytewise and unsigned.
Terms RandomTerms(std::mt19937_64& random, size_t count) {
  static constexpr std::string_view kAlphabet = "aeinrst\xc3\xa9";
  Terms terms;
  uint64_t postings = 0;
  uint64_t positions = 0;
  std::string previous = "m";
  while (terms.size() < count) {
    std::string term = previous.substr(0, random() % (previous.size() + 1));
    const size_t extra = 1 + (random() % 8);
    for (size_t i = 0; i < extra; ++i) {
      term.push_back(kAlphabet[random() % kAlphabet.size()]);
    }
    previous = term;
    const auto df = static_cast<uint32_t>(1 + (random() % 1000));
    terms.emplace(term, TermInfo{.doc_freq = df,
                                 .global_doc_freq = df * (1 + random() % 4),
                                 .collection_freq = df + (random() % 5000),
                                 .max_score = static_cast<float>(random() % 10'000) / 997.0F});
  }
  // Lists lie end to end in term order, as the builder writes them.
  for (auto& [term, info] : terms) {
    info.postings_offset = postings;
    info.positions_offset = positions;
    info.postings_bytes = 1 + (random() % 100'000);
    info.positions_bytes = random() % 300'000;
    postings += info.postings_bytes;
    positions += info.positions_bytes;
  }
  return terms;
}

struct Built {
  std::string dictionary;
  std::string index;
};

Built Build(const Terms& terms) {
  DictionaryWriter writer;
  for (const auto& [term, info] : terms) {
    writer.Add(term, info);
  }
  return {.dictionary = writer.Dictionary(), .index = writer.Index()};
}

TEST(DictionaryTest, FindsEveryTermAcrossBlockBoundaries) {
  std::mt19937_64 random(1);
  for (const size_t count : {1, 31, 32, 33, 64, 65, 1000}) {
    const Terms terms = RandomTerms(random, count);
    const Built built = Build(terms);
    const absl::StatusOr<Dictionary> dictionary = Dictionary::Open(built.dictionary, built.index);
    ASSERT_TRUE(dictionary.ok()) << dictionary.status();
    EXPECT_EQ(dictionary->Blocks(), (count + kDictionaryBlockTerms - 1) / kDictionaryBlockTerms);
    for (const auto& [term, info] : terms) {
      const absl::StatusOr<std::optional<TermInfo>> found = dictionary->Find(term);
      ASSERT_TRUE(found.ok()) << found.status();
      ASSERT_TRUE(found->has_value()) << term;
      ASSERT_EQ(found->value_or(TermInfo{}), info) << term;
    }
  }
}

TEST(DictionaryTest, AbsentTermsAreNotFound) {
  std::mt19937_64 random(2);
  const Terms terms = RandomTerms(random, 500);
  const Built built = Build(terms);
  const absl::StatusOr<Dictionary> dictionary = Dictionary::Open(built.dictionary, built.index);
  ASSERT_TRUE(dictionary.ok());
  std::vector<std::string> probes = {"", "a", "\xff\xff", "zzzz"};
  for (const auto& [term, info] : terms) {
    probes.push_back(term + "q");
    probes.push_back(term.substr(0, term.size() - 1));
  }
  for (const std::string& probe : probes) {
    const absl::StatusOr<std::optional<TermInfo>> found = dictionary->Find(probe);
    ASSERT_TRUE(found.ok()) << found.status();
    EXPECT_EQ(found->has_value(), terms.contains(probe)) << probe;
  }
}

TEST(DictionaryTest, ForEachVisitsTermsInOrder) {
  std::mt19937_64 random(3);
  const Terms terms = RandomTerms(random, 777);
  const Built built = Build(terms);
  const absl::StatusOr<Dictionary> dictionary = Dictionary::Open(built.dictionary, built.index);
  ASSERT_TRUE(dictionary.ok());
  std::vector<std::pair<std::string, TermInfo>> visited;
  ASSERT_TRUE(dictionary
                  ->ForEach([&](std::string_view term, const TermInfo& info) {
                    visited.emplace_back(term, info);
                    return true;
                  })
                  .ok());
  const std::vector<std::pair<std::string, TermInfo>> expected(terms.begin(), terms.end());
  EXPECT_EQ(visited, expected);
}

TEST(DictionaryTest, AnEmptyDictionaryFindsNothing) {
  const DictionaryWriter writer;
  const absl::StatusOr<Dictionary> dictionary =
      Dictionary::Open(writer.Dictionary(), writer.Index());
  ASSERT_TRUE(dictionary.ok());
  const absl::StatusOr<std::optional<TermInfo>> found = dictionary->Find("anything");
  ASSERT_TRUE(found.ok());
  EXPECT_FALSE(found->has_value());
}

TEST(DictionaryTest, FrontCodingSharesPrefixes) {
  DictionaryWriter writer;
  const TermInfo info{.doc_freq = 1, .global_doc_freq = 1, .collection_freq = 1};
  writer.Add("internationalisation", info);
  const size_t first = writer.Dictionary().size();
  writer.Add("internationalist", info);
  // The second entry stores only "t" after the shared prefix "internationalis": two length
  // varints, one suffix byte, five one-byte varints (no offsets) and the four-byte score.
  EXPECT_EQ(writer.Dictionary().size() - first, 2 + 1 + 5 + 4);
}

TEST(DictionaryTest, TruncatedFilesAreDataLossNotCrashes) {
  std::mt19937_64 random(4);
  const Terms terms = RandomTerms(random, 100);
  const Built built = Build(terms);
  for (size_t keep = 0; keep < built.index.size(); ++keep) {
    const absl::StatusOr<Dictionary> dictionary =
        Dictionary::Open(built.dictionary, std::string_view(built.index).substr(0, keep));
    if (dictionary.ok()) {
      continue;
    }
    EXPECT_EQ(dictionary.status().code(), absl::StatusCode::kDataLoss) << keep;
  }
  for (size_t keep = 0; keep < built.dictionary.size(); keep += 3) {
    const absl::StatusOr<Dictionary> dictionary =
        Dictionary::Open(std::string_view(built.dictionary).substr(0, keep), built.index);
    if (!dictionary.ok()) {
      EXPECT_EQ(dictionary.status().code(), absl::StatusCode::kDataLoss);
      continue;
    }
    for (const auto& [term, info] : terms) {
      const absl::StatusOr<std::optional<TermInfo>> found = dictionary->Find(term);
      if (!found.ok()) {
        EXPECT_EQ(found.status().code(), absl::StatusCode::kDataLoss);
      }
    }
  }
}

TEST(DictionaryTest, IndexOffsetsPastTheDictionaryAreDataLoss) {
  DictionaryWriter writer;
  writer.Add("river", TermInfo{.doc_freq = 3, .collection_freq = 4});
  const absl::StatusOr<Dictionary> dictionary = Dictionary::Open("", writer.Index());
  EXPECT_EQ(dictionary.status().code(), absl::StatusCode::kDataLoss);
}

}  // namespace
}  // namespace osprey::index
